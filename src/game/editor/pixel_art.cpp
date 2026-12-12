#include "pixel_art.h"

#include "editor.h"
#include "editor_actions.h"

#include <base/io.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/str.h>

#include <engine/shared/linereader.h>
#include <engine/storage.h>

#include <game/editor/mapitems/image.h>
#include <game/editor/mapitems/layer_group.h>
#include <game/editor/mapitems/layer_tiles.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>

static constexpr const char *const TILESETS_FILE = "editor/pixel_art_tilesets.txt";
static constexpr const char *const SETTINGS_FILE = "editor/pixel_art_settings.txt";
static constexpr const char *const BLOCK_IMAGE_NAME = "pixel_art_block";

// the average color of a box of an RGBA picture, transparent pixels don't color it
static void AverageBox(const uint8_t *pFrom, int FromWidth, int x0, int y0, int x1, int y1, uint8_t *pOut)
{
	int64_t r = 0, g = 0, b = 0, a = 0;
	for(int y = y0; y < y1; y++)
	{
		for(int x = x0; x < x1; x++)
		{
			const uint8_t *pPixel = &pFrom[((size_t)x + (size_t)y * FromWidth) * 4];
			r += pPixel[0] * pPixel[3];
			g += pPixel[1] * pPixel[3];
			b += pPixel[2] * pPixel[3];
			a += pPixel[3];
		}
	}
	pOut[0] = a > 0 ? r / a : 0;
	pOut[1] = a > 0 ? g / a : 0;
	pOut[2] = a > 0 ? b / a : 0;
	pOut[3] = a / ((int64_t)(x1 - x0) * (y1 - y0));
}

// one row of pixels of the picture resized to Width x Height, into pOut
static void ResizedRow(const std::vector<uint8_t> &vFrom, int FromWidth, int FromHeight, int Width, int Height, int Y, uint8_t *pOut)
{
	const int y0 = (int64_t)Y * FromHeight / Height;
	const int y1 = std::max(y0 + 1, (int)(((int64_t)Y + 1) * FromHeight / Height));
	for(int X = 0; X < Width; X++)
	{
		const int x0 = (int64_t)X * FromWidth / Width;
		const int x1 = std::max(x0 + 1, (int)(((int64_t)X + 1) * FromWidth / Width));
		AverageBox(vFrom.data(), FromWidth, x0, y0, x1, y1, pOut + (size_t)X * 4);
	}
}

CTileBaker::CTileBaker(int TilePx, int MaxTilesets, bool MergeSimilar) :
	m_TilePx(TilePx), m_MaxTiles(std::max(0, MaxTilesets) * 255), m_Merge(MergeSimilar)
{
}

int CTileBaker::Add(const uint8_t *pRgba, size_t Stride)
{
	const size_t RowBytes = (size_t)m_TilePx * 4;
	const size_t TileBytes = RowBytes * m_TilePx;
	std::vector<uint8_t> vTile(TileBytes, 0);
	bool Empty = true;
	for(int y = 0; y < m_TilePx; y++)
	{
		const uint8_t *pRow = pRgba + y * Stride;
		uint8_t *pOut = &vTile[y * RowBytes];
		for(size_t i = 0; i < RowBytes; i += 4)
		{
			if(pRow[i + 3] < 4)
				continue; // fully transparent pixels are all the same
			Empty = false;
			for(int c = 0; c < 4; c++)
				pOut[i + c] = m_Merge ? (pRow[i + c] & 0xf8) | 0x04 : pRow[i + c];
		}
	}
	if(Empty)
		return -1;
	uint64_t Hash = 1469598103934665603ull;
	for(const uint8_t Byte : vTile)
	{
		Hash ^= Byte;
		Hash *= 1099511628211ull;
	}
	const auto Range = m_Hashes.equal_range(Hash);
	for(auto It = Range.first; It != Range.second; ++It)
	{
		if(mem_comp(&m_vData[(size_t)It->second * TileBytes], vTile.data(), TileBytes) == 0)
			return It->second;
	}
	if(m_NumTiles >= m_MaxTiles)
		return -2;
	m_vData.insert(m_vData.end(), vTile.begin(), vTile.end());
	m_Hashes.emplace(Hash, m_NumTiles);
	return m_NumTiles++;
}

void CTileBaker::AddImages(CEditorMap *pMap, IGraphics *pGraphics, const char *pBaseName, std::vector<int> &vImages) const
{
	const size_t TileBytes = (size_t)m_TilePx * m_TilePx * 4;
	for(int Set = 0; Set < NumTilesets(); Set++)
	{
		CImageInfo Image;
		Image.m_Width = 16 * m_TilePx;
		Image.m_Height = 16 * m_TilePx;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		Image.Allocate();
		mem_zero(Image.m_pData, Image.DataSize());
		for(int i = 0; i < 255 && Set * 255 + i < m_NumTiles; i++)
		{
			const int Id = Set * 255 + i, Index = i + 1;
			const int Tx = (Index % 16) * m_TilePx, Ty = (Index / 16) * m_TilePx;
			for(int y = 0; y < m_TilePx; y++)
				mem_copy(&Image.m_pData[((size_t)(Ty + y) * Image.m_Width + Tx) * 4], &m_vData[Id * TileBytes + (size_t)y * m_TilePx * 4], (size_t)m_TilePx * 4);
		}
		char aName[128];
		for(int Number = 1;; Number++)
		{
			str_format(aName, sizeof(aName), "%s_%d", pBaseName, Number);
			if(std::none_of(pMap->m_vpImages.begin(), pMap->m_vpImages.end(), [&](const std::shared_ptr<CEditorImage> &pImage) { return str_comp(pImage->m_aName, aName) == 0; }))
				break;
		}
		std::shared_ptr<CEditorImage> pImage = std::make_shared<CEditorImage>(pMap);
		*pImage = std::move(Image);
		str_copy(pImage->m_aName, aName);
		pImage->m_External = 0;
		pImage->m_Texture = pGraphics->LoadTextureRaw(*pImage, pGraphics->TextureLoadFlags(), aName);
		pMap->m_vpImages.push_back(pImage);
		vImages.push_back((int)pMap->m_vpImages.size() - 1);
	}
}

std::vector<std::shared_ptr<CLayerTiles>> CTileBaker::MakeLayers(CEditorMap *pMap, const std::vector<int> &vIds, int Width, int Height, const std::vector<int> &vImages, const char *pName)
{
	std::vector<std::shared_ptr<CLayerTiles>> vpLayers;
	for(size_t Set = 0; Set < vImages.size(); Set++)
	{
		std::shared_ptr<CLayerTiles> pLayer = std::make_shared<CLayerTiles>(pMap, Width, Height);
		if(vImages.size() == 1)
			str_copy(pLayer->m_aName, pName);
		else
			str_format(pLayer->m_aName, sizeof(pLayer->m_aName), "%s %d", pName, (int)Set + 1);
		pLayer->m_Image = vImages[Set];
		for(size_t i = 0; i < vIds.size() && i < (size_t)Width * Height; i++)
		{
			if(vIds[i] >= 0 && vIds[i] / 255 == (int)Set)
				pLayer->m_pTiles[i].m_Index = vIds[i] % 255 + 1;
		}
		vpLayers.push_back(pLayer);
	}
	return vpLayers;
}

void CEditorPixelArt::LoadSettings()
{
	if(m_SettingsLoaded)
		return;
	m_SettingsLoaded = true;
	CLineReader Reader;
	if(!Reader.OpenFile(Storage()->OpenFile(SETTINGS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE)))
		return;
	while(const char *pLine = Reader.Get())
	{
		int Value;
		if(sscanf(pLine, "quad_size %d", &Value) == 1)
			m_QuadSize = std::clamp(Value, 1, 1024);
		else if(sscanf(pLine, "graphic_tile_px %d", &Value) == 1)
			m_GraphicTilePx = std::clamp(Value, 8, 128);
		else if(sscanf(pLine, "graphic_merge %d", &Value) == 1)
			m_GraphicMerge = Value != 0;
	}
}

void CEditorPixelArt::SaveSettings()
{
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(SETTINGS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "quad_size %d\ngraphic_tile_px %d\ngraphic_merge %d\n", m_QuadSize, m_GraphicTilePx, m_GraphicMerge ? 1 : 0);
	io_write(File, aBuf, str_length(aBuf));
	io_close(File);
}

vec2 CEditorPixelArt::ArtSize() const
{
	if(m_GraphicMode || m_BlocksMode)
		return vec2(m_Width * 32.0f, m_Height * 32.0f);
	return vec2((float)m_Width * m_QuadSize, (float)m_Height * m_QuadSize);
}

void CEditorPixelArt::PreviewScroll(int Direction)
{
	if(!m_GraphicMode && !m_BlocksMode)
	{
		const int Step = std::max(1, m_QuadSize / 8);
		m_QuadSize = std::clamp(m_QuadSize + Direction * Step, 1, 1024);
	}
	else
	{
		// more tiles for the same picture, the height follows
		const float Aspect = (float)m_Width / std::max(m_Height, 1);
		const int Step = std::max(1, m_Width / 16);
		m_Width = std::clamp(m_Width + Direction * Step, 1, (int)MAX_RESOLUTION);
		m_Height = std::clamp((int)std::round(m_Width / Aspect), 1, (int)MAX_RESOLUTION);
		m_Dirty = true;
	}
	SaveSettings();
}

void CEditorPixelArt::EndPreview()
{
	m_Previewing = false;
	OpenWindow();
}

void CEditorPixelArt::RenderMapPreview(CLayerGroup *pGroup)
{
	if(!m_Previewing || pGroup == nullptr)
		return;
	const vec2 Size = ArtSize();
	pGroup->MapScreen();
	Graphics()->WrapClamp();
	Graphics()->TextureSet(m_PreviewTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.9f);
	const IGraphics::CQuadItem Quad(0.0f, 0.0f, Size.x, Size.y);
	Graphics()->QuadsDrawTL(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->WrapNormal();
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 0.8f, 0.1f, 1.0f);
	const float Line = 2.0f * Editor()->MapView()->GetWorldZoom();
	const IGraphics::CQuadItem aFrame[] = {
		IGraphics::CQuadItem(0.0f, 0.0f, Size.x, Line),
		IGraphics::CQuadItem(0.0f, Size.y - Line, Size.x, Line),
		IGraphics::CQuadItem(0.0f, 0.0f, Line, Size.y),
		IGraphics::CQuadItem(Size.x - Line, 0.0f, Line, Size.y),
	};
	Graphics()->QuadsDrawTL(aFrame, std::size(aFrame));
	Graphics()->QuadsEnd();
	Ui()->MapScreen();
	char aBuf[160];
	if(!m_GraphicMode && !m_BlocksMode)
		str_format(aBuf, sizeof(aBuf), "Pixel art preview: %d x %d tiles, pixel size %d. Shift+mouse wheel: bigger or smaller. Click: back.", (int)std::ceil(Size.x / 32.0f), (int)std::ceil(Size.y / 32.0f), m_QuadSize);
	else
		str_format(aBuf, sizeof(aBuf), "Pixel art preview: %d x %d tiles. Shift+mouse wheel: bigger or smaller. Click: back.", m_Width, m_Height);
	str_copy(Editor()->m_aTooltip, aBuf);
}

namespace
{
struct SColor
{
	int r, g, b;
};

struct SWeightedColor
{
	SColor m_Color;
	int m_Count;
};

struct SCandidate
{
	int m_Tileset;
	int m_Block;
	SColor m_Color;
};
}

static int ColorDistance(const SColor &Left, const SColor &Right)
{
	const int r = Left.r - Right.r, g = Left.g - Right.g, b = Left.b - Right.b;
	return 2 * r * r + 4 * g * g + 3 * b * b;
}

static SColor ToColor(const ColorRGBA &Color)
{
	return {(int)std::round(Color.r * 255.0f), (int)std::round(Color.g * 255.0f), (int)std::round(Color.b * 255.0f)};
}

static uint32_t PackColor(const uint8_t *pPixel)
{
	return (pPixel[0] << 16) | (pPixel[1] << 8) | pPixel[2];
}

// Median cut: splits the colors of the image into at most MaxColors similar parts
static std::vector<SColor> ReduceColors(std::vector<SWeightedColor> vColors, int MaxColors)
{
	struct SBox
	{
		int m_Begin, m_End, m_Axis, m_Range;
	};
	const auto &&Channel = [](const SColor &Color, int Axis) {
		return Axis == 0 ? Color.r : Axis == 1 ? Color.g : Color.b;
	};
	const auto &&MakeBox = [&](int Begin, int End) {
		SBox Box = {Begin, End, 0, -1};
		for(int Axis = 0; Axis < 3; Axis++)
		{
			int Min = 255, Max = 0;
			for(int i = Begin; i < End; i++)
			{
				Min = std::min(Min, Channel(vColors[i].m_Color, Axis));
				Max = std::max(Max, Channel(vColors[i].m_Color, Axis));
			}
			if(Max - Min > Box.m_Range)
			{
				Box.m_Axis = Axis;
				Box.m_Range = Max - Min;
			}
		}
		return Box;
	};

	std::vector<SBox> vBoxes;
	if(!vColors.empty())
		vBoxes.push_back(MakeBox(0, vColors.size()));
	while((int)vBoxes.size() < MaxColors)
	{
		auto Largest = std::max_element(vBoxes.begin(), vBoxes.end(), [](const SBox &Left, const SBox &Right) { return Left.m_Range < Right.m_Range; });
		if(Largest == vBoxes.end() || Largest->m_Range <= 0)
			break;
		const SBox Box = *Largest;
		std::sort(vColors.begin() + Box.m_Begin, vColors.begin() + Box.m_End, [&](const SWeightedColor &Left, const SWeightedColor &Right) {
			return Channel(Left.m_Color, Box.m_Axis) < Channel(Right.m_Color, Box.m_Axis);
		});
		int64_t Total = 0;
		for(int i = Box.m_Begin; i < Box.m_End; i++)
			Total += vColors[i].m_Count;
		int64_t Seen = 0;
		int Split = Box.m_Begin + 1;
		for(int i = Box.m_Begin; i < Box.m_End - 1; i++)
		{
			Seen += vColors[i].m_Count;
			Split = i + 1;
			if(Seen * 2 >= Total)
				break;
		}
		*Largest = MakeBox(Box.m_Begin, Split);
		vBoxes.push_back(MakeBox(Split, Box.m_End));
	}

	std::vector<SColor> vResult;
	vResult.reserve(vBoxes.size());
	for(const SBox &Box : vBoxes)
	{
		int64_t r = 0, g = 0, b = 0, Total = 0;
		for(int i = Box.m_Begin; i < Box.m_End; i++)
		{
			r += (int64_t)vColors[i].m_Color.r * vColors[i].m_Count;
			g += (int64_t)vColors[i].m_Color.g * vColors[i].m_Count;
			b += (int64_t)vColors[i].m_Color.b * vColors[i].m_Count;
			Total += vColors[i].m_Count;
		}
		vResult.push_back({(int)(r / Total), (int)(g / Total), (int)(b / Total)});
	}
	return vResult;
}

void CEditorPixelArt::AddTileset(const char *pName, ColorRGBA Color)
{
	CTileset &Tileset = m_vTilesets.emplace_back();
	str_copy(Tileset.m_aName, pName);
	Tileset.m_Color = Color;
	Tileset.m_aBlocks[1] = true;
}

std::vector<int> CEditorPixelArt::UsableBlocks(const CTileset &Tileset, int Image) const
{
	std::vector<int> vBlocks;
	for(int Block = 1; Block < NUM_BLOCKS; Block++)
	{
		if(Tileset.m_aBlocks[Block] && BlockColor(Image, Block).a >= 0.05f)
			vBlocks.push_back(Block);
	}
	return vBlocks;
}

void CEditorPixelArt::LoadTilesets()
{
	if(m_TilesetsLoaded)
		return;
	m_TilesetsLoaded = true;

	CLineReader Reader;
	if(!Reader.OpenFile(Storage()->OpenFile(TILESETS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE)))
	{
		AddTileset("Red", ColorRGBA(1.0f, 0.0f, 0.0f, 1.0f));
		AddTileset("Green", ColorRGBA(0.0f, 1.0f, 0.0f, 1.0f));
		AddTileset("Blue", ColorRGBA(0.0f, 0.0f, 1.0f, 1.0f));
		return;
	}
	while(const char *pLine = Reader.Get())
	{
		// red green blue use blocks<tab>name<tab>image[<tab>block:weight,block:weight]
		int r, g, b, Use, Offset = 0;
		char aBlocks[NUM_BLOCKS / 4 + 1];
		if(sscanf(pLine, "%d %d %d %d %64s%n", &r, &g, &b, &Use, aBlocks, &Offset) != 5 || str_length(aBlocks) != NUM_BLOCKS / 4 || pLine[Offset] != '\t' || (int)m_vTilesets.size() >= MAX_TILESETS)
			continue;
		const char *pName = pLine + Offset + 1;
		const char *pImage = str_find(pName, "\t");
		if(pImage == nullptr)
			continue;

		CTileset &Tileset = m_vTilesets.emplace_back();
		str_truncate(Tileset.m_aName, sizeof(Tileset.m_aName), pName, pImage - pName);
		const char *pWeights = str_find(pImage + 1, "\t");
		Tileset.m_Image = pWeights != nullptr ? std::string(pImage + 1, pWeights - (pImage + 1)) : std::string(pImage + 1);
		if(pWeights != nullptr)
		{
			pWeights++;
			int Block, Read = 0;
			float Weight;
			while(sscanf(pWeights, "%d:%f%n", &Block, &Weight, &Read) == 2)
			{
				if(Block >= 0 && Block < NUM_BLOCKS && Weight >= 0.0f)
					Tileset.m_aBlockWeights[Block] = Weight;
				pWeights += Read;
				if(*pWeights == ',')
					pWeights++;
			}
		}
		Tileset.m_Color = ColorRGBA(r / 255.0f, g / 255.0f, b / 255.0f, 1.0f);
		Tileset.m_Use = Use != 0;
		for(int Block = 0; Block < NUM_BLOCKS; Block++)
		{
			const char aDigit[2] = {aBlocks[Block / 4], '\0'};
			Tileset.m_aBlocks[Block] = (strtol(aDigit, nullptr, 16) >> (Block % 4)) & 1;
		}
	}
	if(m_vTilesets.empty())
		AddTileset("Red", ColorRGBA(1.0f, 0.0f, 0.0f, 1.0f));
}

void CEditorPixelArt::SaveTilesets()
{
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(TILESETS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	for(const CTileset &Tileset : m_vTilesets)
	{
		char aBlocks[NUM_BLOCKS / 4 + 1];
		for(int Digit = 0; Digit < NUM_BLOCKS / 4; Digit++)
		{
			int Value = 0;
			for(int Bit = 0; Bit < 4; Bit++)
				Value |= (Tileset.m_aBlocks[Digit * 4 + Bit] ? 1 : 0) << Bit;
			aBlocks[Digit] = "0123456789abcdef"[Value];
		}
		aBlocks[NUM_BLOCKS / 4] = '\0';
		const SColor Color = ToColor(Tileset.m_Color);
		char aLine[IO_MAX_PATH_LENGTH + 128];
		str_format(aLine, sizeof(aLine), "%d %d %d %d %s\t%s\t%s", Color.r, Color.g, Color.b, Tileset.m_Use ? 1 : 0, aBlocks, Tileset.m_aName, Tileset.m_Image.c_str());
		std::string Line = aLine;
		bool FirstWeight = true;
		for(int Block = 1; Block < NUM_BLOCKS; Block++)
		{
			if(!Tileset.m_aBlocks[Block] || std::abs(Tileset.m_aBlockWeights[Block] - 1.0f) < 0.0005f)
				continue;
			str_format(aLine, sizeof(aLine), "%s%d:%.3f", FirstWeight ? "\t" : ",", Block, Tileset.m_aBlockWeights[Block]);
			Line += aLine;
			FirstWeight = false;
		}
		Line += "\n";
		io_write(File, Line.c_str(), Line.size());
	}
	io_close(File);
}

int CEditorPixelArt::FindImage(const std::string &Name) const
{
	if(Name.empty())
		return -1;
	for(size_t Image = 0; Image < Map()->m_vpImages.size(); Image++)
	{
		if(Name == Map()->m_vpImages[Image]->m_aName)
			return Image;
	}
	return -1;
}

ColorRGBA CEditorPixelArt::BlockColor(int Image, int Block) const
{
	const CEditorImage &Tileset = *Map()->m_vpImages[Image];
	if(Tileset.m_pData == nullptr)
		return ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	constexpr int SAMPLES = 8;
	const int TileWidth = Tileset.m_Width / 16, TileHeight = Tileset.m_Height / 16;
	float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
	for(int y = 0; y < SAMPLES; y++)
	{
		for(int x = 0; x < SAMPLES; x++)
		{
			const ColorRGBA Color = Tileset.PixelColor((Block % 16) * TileWidth + x * TileWidth / SAMPLES, (Block / 16) * TileHeight + y * TileHeight / SAMPLES);
			r += Color.r * Color.a;
			g += Color.g * Color.a;
			b += Color.b * Color.a;
			a += Color.a;
		}
	}
	if(a <= 0.0f)
		return ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
	return ColorRGBA(r / a, g / a, b / a, a / (SAMPLES * SAMPLES));
}

bool CEditorPixelArt::LoadSource(const char *pFilepath, int StorageType)
{
	CImageInfo Image;
	if(!Graphics()->LoadPng(Image, pFilepath, StorageType))
		return false;

	m_SourceWidth = Image.m_Width;
	m_SourceHeight = Image.m_Height;
	m_vSource.resize((size_t)m_SourceWidth * m_SourceHeight * 4);
	for(int y = 0; y < m_SourceHeight; y++)
	{
		for(int x = 0; x < m_SourceWidth; x++)
		{
			const ColorRGBA Color = Image.PixelColor(x, y);
			uint8_t *pPixel = &m_vSource[((size_t)x + (size_t)y * m_SourceWidth) * 4];
			pPixel[0] = std::round(Color.r * 255.0f);
			pPixel[1] = std::round(Color.g * 255.0f);
			pPixel[2] = std::round(Color.b * 255.0f);
			pPixel[3] = std::round(Color.a * 255.0f);
		}
	}
	Image.Free();

	m_Width = std::min(m_SourceWidth, 64);
	m_Height = std::clamp((int)std::round(m_Width * (float)m_SourceHeight / m_SourceWidth), 1, MAX_RESOLUTION);
	m_Dirty = true;
	return true;
}

void CEditorPixelArt::ShowImportDialog()
{
	Editor()->m_FileBrowser.ShowFileDialog(IStorage::TYPE_ALL, CFileBrowser::EFileType::IMAGE, "Import image for pixel art", "Open", "mapres", "", CallbackOpen, this);
}

bool CEditorPixelArt::CallbackOpen(const char *pFilepath, int StorageType, void *pUser)
{
	CEditorPixelArt *pThis = static_cast<CEditorPixelArt *>(pUser);
	if(!pThis->LoadSource(pFilepath, StorageType))
	{
		pThis->Editor()->ShowFileDialogError("Failed to load image from file '%s'.", pFilepath);
		return false;
	}
	pThis->OpenWindow();
	return false;
}

void CEditorPixelArt::OpenWindow()
{
	LoadTilesets();
	LoadSettings();
	m_SelectedTileset = std::clamp(m_SelectedTileset, 0, (int)m_vTilesets.size() - 1);
	m_NameInput.Set(m_vTilesets[m_SelectedTileset].m_aName);
	const CUIRect *pScreen = Ui()->Screen();
	constexpr float WINDOW_WIDTH = 728.0f;
	constexpr float WINDOW_HEIGHT = 452.0f;
	Ui()->DoPopupMenu(&m_PopupId, pScreen->w / 2.0f - WINDOW_WIDTH / 2.0f, pScreen->h / 2.0f - WINDOW_HEIGHT / 2.0f, WINDOW_WIDTH, WINDOW_HEIGHT, this, PopupWindow);
}

void CEditorPixelArt::Process()
{
	m_Dirty = false;
	m_vLayers.clear();
	if(m_vSource.empty())
		return;

	if(m_GraphicMode)
	{
		// the picture as it is, at the shape of the tiles it will cover
		const float Aspect = (float)m_Width / m_Height;
		const int PreviewW = Aspect >= 1.0f ? 512 : std::max(1, (int)(512 * Aspect));
		const int PreviewH = Aspect >= 1.0f ? std::max(1, (int)(512 / Aspect)) : 512;
		CImageInfo Preview;
		Preview.m_Width = PreviewW;
		Preview.m_Height = PreviewH;
		Preview.m_Format = CImageInfo::FORMAT_RGBA;
		Preview.Allocate();
		for(int y = 0; y < PreviewH; y++)
			ResizedRow(m_vSource, m_SourceWidth, m_SourceHeight, PreviewW, PreviewH, y, &Preview.m_pData[(size_t)y * PreviewW * 4]);
		Graphics()->UnloadTexture(&m_PreviewTexture);
		m_PreviewTexture = Graphics()->LoadTextureRaw(Preview, 0, "pixel_art_preview");
		m_PreviewAspect = Aspect;
		Preview.Free();
		const int Free = MAX_MAPIMAGES - (int)Map()->m_vpImages.size();
		str_format(m_aStatus, sizeof(m_aStatus), "%d x %d tiles of %d px, made of new tilesets (%d free images, 255 tiles each)", m_Width, m_Height, m_GraphicTilePx, Free);
		return;
	}

	// resize, every pixel of the art is the average of the image pixels it covers
	std::vector<uint8_t> vPixels((size_t)m_Width * m_Height * 4);
	const auto &&Average = [&](const std::vector<uint8_t> &vFrom, int FromWidth, int x0, int y0, int x1, int y1, uint8_t *pOut) {
		int64_t r = 0, g = 0, b = 0, a = 0;
		for(int y = y0; y < y1; y++)
		{
			for(int x = x0; x < x1; x++)
			{
				const uint8_t *pPixel = &vFrom[((size_t)x + (size_t)y * FromWidth) * 4];
				r += pPixel[0] * pPixel[3];
				g += pPixel[1] * pPixel[3];
				b += pPixel[2] * pPixel[3];
				a += pPixel[3];
			}
		}
		pOut[0] = a > 0 ? r / a : 0;
		pOut[1] = a > 0 ? g / a : 0;
		pOut[2] = a > 0 ? b / a : 0;
		pOut[3] = a / ((int64_t)(x1 - x0) * (y1 - y0));
	};
	for(int y = 0; y < m_Height; y++)
	{
		const int y0 = (int64_t)y * m_SourceHeight / m_Height;
		const int y1 = std::max(y0 + 1, (int)(((int64_t)y + 1) * m_SourceHeight / m_Height));
		for(int x = 0; x < m_Width; x++)
		{
			const int x0 = (int64_t)x * m_SourceWidth / m_Width;
			const int x1 = std::max(x0 + 1, (int)(((int64_t)x + 1) * m_SourceWidth / m_Width));
			Average(m_vSource, m_SourceWidth, x0, y0, x1, y1, &vPixels[((size_t)x + (size_t)y * m_Width) * 4]);
		}
	}

	// pixelate, bigger squares of one color
	if(m_Pixelate > 1)
	{
		const std::vector<uint8_t> vFrom = vPixels;
		for(int y = 0; y < m_Height; y += m_Pixelate)
		{
			for(int x = 0; x < m_Width; x += m_Pixelate)
			{
				uint8_t aColor[4];
				const int x1 = std::min(x + m_Pixelate, m_Width), y1 = std::min(y + m_Pixelate, m_Height);
				Average(vFrom, m_Width, x, y, x1, y1, aColor);
				for(int Fill = y; Fill < y1; Fill++)
				{
					for(int FillX = x; FillX < x1; FillX++)
						mem_copy(&vPixels[((size_t)FillX + (size_t)Fill * m_Width) * 4], aColor, sizeof(aColor));
				}
			}
		}
	}

	std::map<uint32_t, int> Histogram;
	const size_t NumCells = (size_t)m_Width * m_Height;
	for(size_t Cell = 0; Cell < NumCells; Cell++)
	{
		if(vPixels[Cell * 4 + 3] >= 128)
			Histogram[PackColor(&vPixels[Cell * 4])]++;
	}
	const auto &&Unpack = [](uint32_t Packed) {
		return SColor{(int)(Packed >> 16) & 255, (int)(Packed >> 8) & 255, (int)Packed & 255};
	};

	// what every color of the image becomes
	struct SMapped
	{
		int m_Layer;
		int m_Block;
	};
	std::map<uint32_t, SMapped> Mapped;
	// the tileset of every layer, if the layer uses one
	std::vector<const CTileset *> vpLayerTilesets;
	const int MaxColors = m_BlocksMode ? std::min(m_MaxColors, (int)MAX_BLOCK_LAYERS) : m_MaxColors;
	bool NoTileset = false;
	if(!m_BlocksMode || m_AutoColors)
	{
		int BaseImage = -1, BaseBlock = 1;
		const CTileset *pBaseTileset = nullptr;
		if(m_BlocksMode)
		{
			auto Base = std::find_if(m_vTilesets.begin(), m_vTilesets.end(), [](const CTileset &Tileset) { return Tileset.m_Use; });
			if(Base != m_vTilesets.end())
			{
				BaseImage = FindImage(Base->m_Image);
				pBaseTileset = &*Base;
				auto First = std::find(Base->m_aBlocks.begin() + 1, Base->m_aBlocks.end(), true);
				if(BaseImage >= 0 && First != Base->m_aBlocks.end())
					BaseBlock = First - Base->m_aBlocks.begin();
			}
		}
		std::vector<SWeightedColor> vColors;
		vColors.reserve(Histogram.size());
		for(const auto &[Packed, Count] : Histogram)
			vColors.push_back({Unpack(Packed), Count});
		const std::vector<SColor> vPalette = ReduceColors(std::move(vColors), MaxColors);
		for(size_t Index = 0; Index < vPalette.size(); Index++)
		{
			CArtLayer &Layer = m_vLayers.emplace_back();
			str_format(Layer.m_aName, sizeof(Layer.m_aName), "Color %d", (int)Index + 1);
			Layer.m_Color = ColorRGBA(vPalette[Index].r / 255.0f, vPalette[Index].g / 255.0f, vPalette[Index].b / 255.0f, 1.0f);
			Layer.m_Image = BaseImage;
			vpLayerTilesets.push_back(pBaseTileset);
		}
		for(const auto &[Packed, Count] : Histogram)
		{
			const SColor Color = Unpack(Packed);
			int Best = 0;
			for(size_t Index = 1; Index < vPalette.size(); Index++)
			{
				if(ColorDistance(Color, vPalette[Index]) < ColorDistance(Color, vPalette[Best]))
					Best = Index;
			}
			Mapped[Packed] = {Best, BaseBlock};
		}
	}
	else
	{
		std::vector<SCandidate> vCandidates;
		std::vector<int> vImages(m_vTilesets.size(), -1);
		for(size_t Tileset = 0; Tileset < m_vTilesets.size(); Tileset++)
		{
			const CTileset &Current = m_vTilesets[Tileset];
			if(!Current.m_Use)
				continue;
			vImages[Tileset] = FindImage(Current.m_Image);
			if(vImages[Tileset] < 0)
			{
				vCandidates.push_back({(int)Tileset, 1, ToColor(Current.m_Color)});
				continue;
			}
			for(int Block = 1; Block < NUM_BLOCKS; Block++)
			{
				if(!Current.m_aBlocks[Block] || Current.m_aBlockWeights[Block] <= 0.0f)
					continue;
				const ColorRGBA Color = BlockColor(vImages[Tileset], Block);
				if(Color.a < 0.05f)
					continue;
				vCandidates.push_back({(int)Tileset, Block, ToColor(ColorRGBA(Color.r * Current.m_Color.r, Color.g * Current.m_Color.g, Color.b * Current.m_Color.b, 1.0f))});
			}
		}
		NoTileset = vCandidates.empty();

		// the tilesets used the least are dropped until the color limit fits
		std::vector<bool> vDropped(m_vTilesets.size(), false);
		std::map<uint32_t, const SCandidate *> Nearest;
		while(!NoTileset)
		{
			std::vector<int64_t> vUsed(m_vTilesets.size(), 0);
			for(const auto &[Packed, Count] : Histogram)
			{
				const SColor Color = Unpack(Packed);
				const SCandidate *pBest = nullptr;
				for(const SCandidate &Candidate : vCandidates)
				{
					if(!vDropped[Candidate.m_Tileset] && (pBest == nullptr || ColorDistance(Color, Candidate.m_Color) < ColorDistance(Color, pBest->m_Color)))
						pBest = &Candidate;
				}
				Nearest[Packed] = pBest;
				vUsed[pBest->m_Tileset] += Count;
			}
			int Active = 0, Least = -1;
			for(size_t Tileset = 0; Tileset < vUsed.size(); Tileset++)
			{
				if(vUsed[Tileset] == 0)
					continue;
				Active++;
				if(Least < 0 || vUsed[Tileset] < vUsed[Least])
					Least = Tileset;
			}
			if(Active <= MaxColors || Active <= 1)
				break;
			vDropped[Least] = true;
		}

		std::vector<int> vLayerOfTileset(m_vTilesets.size(), -1);
		for(const auto &[Packed, pCandidate] : Nearest)
		{
			int &Layer = vLayerOfTileset[pCandidate->m_Tileset];
			if(Layer < 0)
			{
				Layer = m_vLayers.size();
				CArtLayer &NewLayer = m_vLayers.emplace_back();
				str_copy(NewLayer.m_aName, m_vTilesets[pCandidate->m_Tileset].m_aName);
				NewLayer.m_Color = m_vTilesets[pCandidate->m_Tileset].m_Color;
				NewLayer.m_Image = vImages[pCandidate->m_Tileset];
				vpLayerTilesets.push_back(&m_vTilesets[pCandidate->m_Tileset]);
			}
			Mapped[Packed] = {Layer, pCandidate->m_Block};
		}
	}

	// all selected blocks of a layer are spread over its cells by their share
	struct SLayerBlocks
	{
		std::vector<int> m_vBlocks;
		float m_TotalWeight = 0.0f;
	};
	std::vector<SLayerBlocks> vLayerBlocks(m_vLayers.size());
	for(size_t Layer = 0; Layer < m_vLayers.size(); Layer++)
	{
		const CTileset *pTileset = vpLayerTilesets[Layer];
		if(pTileset == nullptr || m_vLayers[Layer].m_Image < 0)
			continue;
		for(const int Block : UsableBlocks(*pTileset, m_vLayers[Layer].m_Image))
		{
			if(pTileset->m_aBlockWeights[Block] <= 0.0f)
				continue;
			vLayerBlocks[Layer].m_vBlocks.push_back(Block);
			vLayerBlocks[Layer].m_TotalWeight += pTileset->m_aBlockWeights[Block];
		}
	}

	m_vCellLayers.assign(NumCells, -1);
	m_vCellBlocks.assign(NumCells, 0);
	for(size_t Cell = 0; Cell < NumCells; Cell++)
	{
		if(vPixels[Cell * 4 + 3] < 128)
			continue;
		auto Found = Mapped.find(PackColor(&vPixels[Cell * 4]));
		if(Found != Mapped.end())
		{
			m_vCellLayers[Cell] = Found->second.m_Layer;
			m_vCellBlocks[Cell] = Found->second.m_Block;
			const SLayerBlocks &Blocks = vLayerBlocks[Found->second.m_Layer];
			if(!Blocks.m_vBlocks.empty())
			{
				// depends only on the cell, so the blocks stay in place when the preview is made again
				uint32_t Hash = (uint32_t)Cell;
				Hash ^= Hash >> 16;
				Hash *= 0x85ebca6bu;
				Hash ^= Hash >> 13;
				Hash *= 0xc2b2ae35u;
				Hash ^= Hash >> 16;
				float Pick = (Hash % 100000u) / 100000.0f * Blocks.m_TotalWeight;
				const CTileset *pTileset = vpLayerTilesets[Found->second.m_Layer];
				for(const int Block : Blocks.m_vBlocks)
				{
					m_vCellBlocks[Cell] = Block;
					Pick -= pTileset->m_aBlockWeights[Block];
					if(Pick < 0.0f)
						break;
				}
			}
		}
	}

	// preview, drawn with the real blocks
	const int Scale = std::clamp(512 / std::max(m_Width, m_Height), 1, 64);
	CImageInfo Preview;
	Preview.m_Width = m_Width * Scale;
	Preview.m_Height = m_Height * Scale;
	Preview.m_Format = CImageInfo::FORMAT_RGBA;
	Preview.Allocate();
	for(int y = 0; y < (int)Preview.m_Height; y++)
	{
		for(int x = 0; x < (int)Preview.m_Width; x++)
		{
			const size_t Cell = (size_t)(x / Scale) + (size_t)(y / Scale) * m_Width;
			ColorRGBA Color(0.0f, 0.0f, 0.0f, 0.0f);
			if(m_vCellLayers[Cell] >= 0)
			{
				const CArtLayer &Layer = m_vLayers[m_vCellLayers[Cell]];
				Color = Layer.m_Color;
				if(m_BlocksMode && Layer.m_Image >= 0 && Map()->m_vpImages[Layer.m_Image]->m_pData != nullptr)
				{
					const CEditorImage &Tileset = *Map()->m_vpImages[Layer.m_Image];
					const int Block = m_vCellBlocks[Cell];
					const int TileWidth = Tileset.m_Width / 16, TileHeight = Tileset.m_Height / 16;
					const ColorRGBA Tile = Tileset.PixelColor((Block % 16) * TileWidth + (x % Scale) * TileWidth / Scale, (Block / 16) * TileHeight + (y % Scale) * TileHeight / Scale);
					Color = ColorRGBA(Tile.r * Color.r, Tile.g * Color.g, Tile.b * Color.b, Tile.a);
				}
			}
			Preview.SetPixelColor(x, y, Color);
		}
	}
	Graphics()->UnloadTexture(&m_PreviewTexture);
	m_PreviewTexture = Graphics()->LoadTextureRaw(Preview, 0, "pixel_art_preview");
	m_PreviewAspect = (float)m_Width / m_Height;
	Preview.Free();

	if(NoTileset)
		str_copy(m_aStatus, "Choose at least one tileset and block to use.");
	else if(!m_BlocksMode && m_Width * m_Height > MAX_QUAD_PIXELS)
		str_format(m_aStatus, sizeof(m_aStatus), "%d x %d pixels, %d colors: many quads, the map can get slow", m_Width, m_Height, (int)m_vLayers.size());
	else if(m_BlocksMode)
		str_format(m_aStatus, sizeof(m_aStatus), "%d x %d blocks, %d tile layers", m_Width, m_Height, (int)m_vLayers.size());
	else
		str_format(m_aStatus, sizeof(m_aStatus), "%d x %d pixels, %d colors, 1 quad layer", m_Width, m_Height, (int)m_vLayers.size());
}

bool CEditorPixelArt::CanCreate() const
{
	if(m_GraphicMode)
		return !m_vSource.empty();
	if(m_vLayers.empty())
		return false;
	if(!m_BlocksMode || Map()->m_vpImages.size() < MAX_MAPIMAGES || FindImage(BLOCK_IMAGE_NAME) >= 0)
		return true;
	return std::none_of(m_vLayers.begin(), m_vLayers.end(), [](const CArtLayer &Layer) { return Layer.m_Image < 0; });
}

void CEditorPixelArt::UniqueGroupName(char *pName, int NameSize) const
{
	for(int Number = 1; Number < 1000; Number++)
	{
		// names of groups have at most 11 characters
		if(Number == 1)
			str_copy(pName, "Pixel art", NameSize);
		else
			str_format(pName, NameSize, Number < 10 ? "Pixel art %d" : Number < 100 ? "Pixel art%d" : "PixelArt%d", Number);
		const bool Taken = std::any_of(Map()->m_vpGroups.begin(), Map()->m_vpGroups.end(), [&](const std::shared_ptr<CLayerGroup> &pGroup) { return str_comp(pGroup->m_aName, pName) == 0; });
		if(!Taken)
			return;
	}
}

bool CEditorPixelArt::CreateGraphic()
{
	const int Px = m_GraphicTilePx, W = m_Width, H = m_Height;
	const int Free = MAX_MAPIMAGES - (int)Map()->m_vpImages.size();
	if(Free <= 0)
	{
		str_copy(m_aStatus, "The map has the most images already, remove some first.");
		return false;
	}
	CTileBaker Baker(Px, Free, m_GraphicMerge);
	std::vector<int> vIds((size_t)W * H, -1);
	const int CanvasW = W * Px, CanvasH = H * Px;
	std::vector<uint8_t> vStrip((size_t)CanvasW * Px * 4);
	for(int Ty = 0; Ty < H; Ty++)
	{
		for(int y = 0; y < Px; y++)
			ResizedRow(m_vSource, m_SourceWidth, m_SourceHeight, CanvasW, CanvasH, Ty * Px + y, &vStrip[(size_t)y * CanvasW * 4]);
		for(int Tx = 0; Tx < W; Tx++)
		{
			const int Id = Baker.Add(&vStrip[(size_t)Tx * Px * 4], (size_t)CanvasW * 4);
			if(Id == -2)
			{
				str_format(m_aStatus, sizeof(m_aStatus), "More than %d different tiles: make it smaller, use fewer tile pixels or merge similar.", Free * 255);
				return false;
			}
			vIds[(size_t)Ty * W + Tx] = Id;
		}
	}
	if(Baker.NumTiles() == 0)
	{
		str_copy(m_aStatus, "The image is empty.");
		return false;
	}

	char aGroupName[12];
	UniqueGroupName(aGroupName, sizeof(aGroupName));
	std::vector<int> vImages;
	Baker.AddImages(Map(), Graphics(), "pixel_graphic", vImages);
	std::shared_ptr<CLayerGroup> pGroup = Map()->NewGroup();
	str_copy(pGroup->m_aName, aGroupName);
	for(const std::shared_ptr<CLayerTiles> &pLayer : CTileBaker::MakeLayers(Map(), vIds, W, H, vImages, "Graphic"))
		pGroup->AddLayer(pLayer);
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionQuadArt>(Map(), pGroup, "Add pixel art graphic"));
	Map()->OnModify();
	return true;
}

void CEditorPixelArt::Create()
{
	char aGroupName[12];
	UniqueGroupName(aGroupName, sizeof(aGroupName));

	if(!m_BlocksMode)
	{
		CImageInfo Image;
		Image.m_Width = m_Width;
		Image.m_Height = m_Height;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		Image.Allocate();
		for(int y = 0; y < m_Height; y++)
		{
			for(int x = 0; x < m_Width; x++)
			{
				const int Layer = m_vCellLayers[(size_t)x + (size_t)y * m_Width];
				Image.SetPixelColor(x, y, Layer < 0 ? ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f) : m_vLayers[Layer].m_Color);
			}
		}
		CQuadArtParameters Parameters;
		Parameters.m_ImagePixelSize = 1;
		Parameters.m_QuadPixelSize = m_QuadSize;
		Parameters.m_Centralize = false;
		Parameters.m_Optimize = true;
		str_copy(Parameters.m_aFilename, aGroupName);
		Map()->AddQuadArt(std::move(Image), Parameters, false);
		return;
	}

	// layers without a tileset use one white block, the color of the layer tints it
	int BlockImage = -1;
	if(std::any_of(m_vLayers.begin(), m_vLayers.end(), [](const CArtLayer &Layer) { return Layer.m_Image < 0; }))
	{
		BlockImage = FindImage(BLOCK_IMAGE_NAME);
		if(BlockImage < 0)
		{
			CImageInfo Image;
			Image.m_Width = 256;
			Image.m_Height = 256;
			Image.m_Format = CImageInfo::FORMAT_RGBA;
			Image.Allocate();
			std::fill_n(Image.m_pData, Image.DataSize(), 255);

			std::shared_ptr<CEditorImage> pEditorImage = std::make_shared<CEditorImage>(Map());
			*pEditorImage = std::move(Image);
			pEditorImage->m_Texture = Graphics()->LoadTextureRaw(*pEditorImage, Graphics()->TextureLoadFlags(), BLOCK_IMAGE_NAME);
			pEditorImage->m_External = 0;
			str_copy(pEditorImage->m_aName, BLOCK_IMAGE_NAME);
			Map()->m_vpImages.push_back(pEditorImage);
			BlockImage = Map()->m_vpImages.size() - 1;
		}
	}

	std::shared_ptr<CLayerGroup> pGroup = Map()->NewGroup();
	str_copy(pGroup->m_aName, aGroupName);
	for(size_t Index = 0; Index < m_vLayers.size(); Index++)
	{
		const CArtLayer &Art = m_vLayers[Index];
		std::shared_ptr<CLayerTiles> pLayer = std::make_shared<CLayerTiles>(Map(), m_Width, m_Height);
		str_copy(pLayer->m_aName, Art.m_aName);
		pLayer->m_Image = Art.m_Image < 0 ? BlockImage : Art.m_Image;
		const SColor Color = ToColor(Art.m_Color);
		pLayer->m_Color = CColor{Color.r, Color.g, Color.b, 255};
		for(size_t Cell = 0; Cell < m_vCellLayers.size(); Cell++)
		{
			if(m_vCellLayers[Cell] == (int)Index)
				pLayer->m_pTiles[Cell].m_Index = m_vCellBlocks[Cell];
		}
		pGroup->AddLayer(pLayer);
	}
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionQuadArt>(Map(), pGroup, "Add pixel art"));
	Map()->OnModify();
}

void CEditorPixelArt::RenderPreview(CUIRect View)
{
	View.Draw(ColorRGBA(0.1f, 0.1f, 0.1f, 1.0f), IGraphics::CORNER_NONE, 0.0f);
	CUIRect Image = View;
	if(m_PreviewAspect > View.w / View.h)
	{
		Image.h = View.w / m_PreviewAspect;
		Image.y += (View.h - Image.h) / 2.0f;
	}
	else
	{
		Image.w = View.h * m_PreviewAspect;
		Image.x += (View.w - Image.w) / 2.0f;
	}
	Graphics()->WrapClamp();
	Graphics()->TextureSet(m_PreviewTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	const IGraphics::CQuadItem Quad(Image.x, Image.y, Image.w, Image.h);
	Graphics()->QuadsDrawTL(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->WrapNormal();
}

void CEditorPixelArt::RenderTilesetList(CUIRect View)
{
	CUIRect Row;
	View.HSplitTop(13.0f, &Row, &View);
	Ui()->DoLabel(&Row, "Tilesets", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(2.0f, nullptr, &View);

	for(int Index = 0; Index < (int)m_vTilesets.size(); Index++)
	{
		CTileset &Tileset = m_vTilesets[Index];
		CUIRect Color, Use;
		View.HSplitTop(14.0f, &Row, &View);
		Row.VSplitRight(28.0f, &Row, &Use);
		Row.VSplitLeft(14.0f, &Color, &Row);
		Color.Margin(2.0f, &Color);
		Color.Draw(Tileset.m_Color, IGraphics::CORNER_ALL, 2.0f);
		if(Editor()->DoButton_MenuItem(&m_aaTilesetRowIds[Index][0], Tileset.m_aName, Index == m_SelectedTileset ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Click to edit this tileset."))
		{
			m_SelectedTileset = Index;
			m_NameInput.Set(Tileset.m_aName);
		}
		if(Editor()->DoButton_Ex(&m_aaTilesetRowIds[Index][1], Tileset.m_Use ? "On" : "Off", Tileset.m_Use ? 1 : 0, &Use, BUTTONFLAG_LEFT, "Use this tileset for the pixel art.", IGraphics::CORNER_ALL))
		{
			Tileset.m_Use = !Tileset.m_Use;
			m_Dirty = true;
			m_TilesetsChanged = true;
		}
	}

	CUIRect Add, Remove;
	View.HSplitBottom(14.0f, nullptr, &Row);
	Row.VSplitMid(&Add, &Remove, 4.0f);
	if(Editor()->DoButton_Editor(&m_AddButtonId, "Add", (int)m_vTilesets.size() < MAX_TILESETS ? 0 : -1, &Add, BUTTONFLAG_LEFT, "Add a new tileset.") && (int)m_vTilesets.size() < MAX_TILESETS)
	{
		AddTileset("New", ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		m_SelectedTileset = m_vTilesets.size() - 1;
		m_NameInput.Set(m_vTilesets[m_SelectedTileset].m_aName);
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
	if(Editor()->DoButton_Editor(&m_RemoveButtonId, "Remove", m_vTilesets.size() > 1 ? 0 : -1, &Remove, BUTTONFLAG_LEFT, "Remove the selected tileset.") && m_vTilesets.size() > 1)
	{
		m_vTilesets.erase(m_vTilesets.begin() + m_SelectedTileset);
		m_SelectedTileset = std::min(m_SelectedTileset, (int)m_vTilesets.size() - 1);
		m_NameInput.Set(m_vTilesets[m_SelectedTileset].m_aName);
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
}

void CEditorPixelArt::RenderTilesetEditor(CUIRect View)
{
	CTileset &Tileset = m_vTilesets[m_SelectedTileset];
	CUIRect Row, Label, Box;
	View.HSplitTop(13.0f, &Row, &View);
	Row.VSplitMid(&Label, &Box);
	Ui()->DoLabel(&Label, "Name", 10.0f, TEXTALIGN_ML);
	if(Editor()->DoEditBox(&m_NameInput, &Box, 10.0f, IGraphics::CORNER_ALL, "Name of the layers made with this tileset."))
	{
		str_copy(Tileset.m_aName, m_NameInput.GetString());
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
	View.HSplitTop(2.0f, nullptr, &View);

	const int Image = FindImage(Tileset.m_Image);
	enum
	{
		PROP_IMAGE = 0,
		PROP_COLOR,
	};
	CProperty aProps[] = {
		{"Tileset (None = block)", Image, PROPTYPE_IMAGE, -1, 0},
		{"Color", Tileset.m_Color.PackAlphaLast(), PROPTYPE_COLOR, 0, 0},
		{nullptr},
	};
	int NewVal = 0;
	const int Prop = Editor()->DoProperties(&View, aProps, m_aTilesetPropIds, &NewVal);
	if(Prop == PROP_IMAGE)
	{
		Tileset.m_Image = NewVal >= 0 ? Map()->m_vpImages[NewVal]->m_aName : "";
		Tileset.m_aBlocks = {};
		Tileset.m_aBlocks[1] = true;
		Tileset.m_aBlockWeights.fill(1.0f);
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
	else if(Prop == PROP_COLOR)
	{
		Tileset.m_Color = ColorRGBA::UnpackAlphaLast<ColorRGBA>(NewVal);
		Tileset.m_Color.a = 1.0f;
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
	View.HSplitTop(4.0f, nullptr, &View);

	if(Image < 0)
	{
		View.HSplitTop(13.0f, &Row, &View);
		Ui()->DoLabel(&Row, "A plain block in this color.", 10.0f, TEXTALIGN_ML);
		return;
	}

	View.HSplitTop(13.0f, &Row, &View);
	Ui()->DoLabel(&Row, "Blocks to use:", 10.0f, TEXTALIGN_ML);
	CUIRect Clear, Percent;
	Row.VSplitRight(40.0f, &Row, &Clear);
	Row.VSplitRight(2.0f, &Row, nullptr);
	Row.VSplitRight(40.0f, nullptr, &Percent);
	if(Editor()->DoButton_Editor(&m_ClearButtonId, "Clear", 0, &Clear, BUTTONFLAG_LEFT, "Deselect all blocks."))
	{
		Tileset.m_aBlocks = {};
		Tileset.m_aBlockWeights.fill(1.0f);
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
	const size_t NumUsable = UsableBlocks(Tileset, Image).size();
	if(Editor()->DoButton_Editor(&m_PercentButtonId, "%", NumUsable > 0 ? 0 : -1, &Percent, BUTTONFLAG_LEFT, "Set how much of each selected block the art uses.") && NumUsable > 0)
	{
		const float Height = std::clamp(32.0f + NumUsable * 20.0f, 60.0f, 340.0f);
		Ui()->DoPopupMenu(&m_PercentPopupId, Ui()->MouseX(), Ui()->MouseY(), 170.0f, Height, this, PopupBlockPercents);
	}
	View.HSplitTop(2.0f, nullptr, &View);

	CUIRect Grid;
	View.VSplitLeft(208.0f, &Grid, nullptr);
	Grid.h = 208.0f;
	Grid.Draw(ColorRGBA(0.1f, 0.1f, 0.1f, 1.0f), IGraphics::CORNER_NONE, 0.0f);
	const float CellSize = Grid.w / 16.0f;

	Graphics()->WrapClamp();
	Graphics()->TextureSet(Map()->m_vpImages[Image]->m_Texture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	const IGraphics::CQuadItem Quad(Grid.x, Grid.y, Grid.w, Grid.h);
	Graphics()->QuadsDrawTL(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->WrapNormal();

	const bool Hovered = Ui()->MouseHovered(&Grid);
	const int HoveredBlock = Hovered ? std::clamp((int)((Ui()->MouseX() - Grid.x) / CellSize), 0, 15) + 16 * std::clamp((int)((Ui()->MouseY() - Grid.y) / CellSize), 0, 15) : -1;
	const int DragX = std::clamp((int)((Ui()->MouseX() - Grid.x) / CellSize), 0, 15);
	const int DragY = std::clamp((int)((Ui()->MouseY() - Grid.y) / CellSize), 0, 15);
	const int DragLeft = std::min(m_GridDragStartX, DragX), DragRight = std::max(m_GridDragStartX, DragX);
	const int DragTop = std::min(m_GridDragStartY, DragY), DragBottom = std::max(m_GridDragStartY, DragY);
	const bool DragRemove = Input()->ShiftIsPressed();
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	for(int Block = 1; Block < NUM_BLOCKS; Block++)
	{
		const float CellX = Grid.x + (Block % 16) * CellSize, CellY = Grid.y + (Block / 16) * CellSize;
		if(m_GridDragging && Block % 16 >= DragLeft && Block % 16 <= DragRight && Block / 16 >= DragTop && Block / 16 <= DragBottom)
		{
			if(DragRemove)
				Graphics()->SetColor(1.0f, 0.2f, 0.2f, 0.45f);
			else
				Graphics()->SetColor(1.0f, 1.0f, 0.0f, 0.35f);
			const IGraphics::CQuadItem Cell(CellX, CellY, CellSize, CellSize);
			Graphics()->QuadsDrawTL(&Cell, 1);
		}
		if(Block == HoveredBlock)
		{
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.3f);
			const IGraphics::CQuadItem Cell(CellX, CellY, CellSize, CellSize);
			Graphics()->QuadsDrawTL(&Cell, 1);
		}
		if(Tileset.m_aBlocks[Block])
		{
			constexpr float FRAME = 1.5f;
			Graphics()->SetColor(1.0f, 1.0f, 0.0f, 1.0f);
			const IGraphics::CQuadItem aFrame[] = {
				IGraphics::CQuadItem(CellX, CellY, CellSize, FRAME),
				IGraphics::CQuadItem(CellX, CellY + CellSize - FRAME, CellSize, FRAME),
				IGraphics::CQuadItem(CellX, CellY, FRAME, CellSize),
				IGraphics::CQuadItem(CellX + CellSize - FRAME, CellY, FRAME, CellSize),
			};
			Graphics()->QuadsDrawTL(aFrame, std::size(aFrame));
		}
	}
	Graphics()->QuadsEnd();

	Editor()->DoButtonLogic(&m_GridButtonId, 0, &Grid, BUTTONFLAG_LEFT, "Click on the blocks that the pixel art may use. Hold the left mouse button to select an area, with shift to deselect it.");
	if(Ui()->CheckActiveItem(&m_GridButtonId))
	{
		if(!m_GridDragging)
		{
			m_GridDragging = true;
			m_GridDragStartX = DragX;
			m_GridDragStartY = DragY;
		}
	}
	else if(m_GridDragging)
	{
		m_GridDragging = false;
		if(DragLeft == DragRight && DragTop == DragBottom && !DragRemove)
		{
			const int Block = DragTop * 16 + DragLeft;
			if(Block > 0)
				Tileset.m_aBlocks[Block] = !Tileset.m_aBlocks[Block];
		}
		else
		{
			for(int y = DragTop; y <= DragBottom; y++)
				for(int x = DragLeft; x <= DragRight; x++)
					if(y * 16 + x > 0)
						Tileset.m_aBlocks[y * 16 + x] = !DragRemove;
		}
		// a block that gets selected again starts with an average share
		for(int Block = 1; Block < NUM_BLOCKS; Block++)
		{
			if(!Tileset.m_aBlocks[Block])
				Tileset.m_aBlockWeights[Block] = 1.0f;
		}
		m_Dirty = true;
		m_TilesetsChanged = true;
	}
}

CUi::EPopupMenuFunctionResult CEditorPixelArt::PopupBlockPercents(void *pContext, CUIRect View, bool Active)
{
	CEditorPixelArt *pThis = static_cast<CEditorPixelArt *>(pContext);
	CTileset &Tileset = pThis->m_vTilesets[pThis->m_SelectedTileset];
	const int Image = pThis->FindImage(Tileset.m_Image);
	if(Image < 0)
		return CUi::POPUP_CLOSE_CURRENT;
	const std::vector<int> vBlocks = pThis->UsableBlocks(Tileset, Image);
	if(vBlocks.empty())
		return CUi::POPUP_CLOSE_CURRENT;

	float TotalWeight = 0.0f;
	for(const int Block : vBlocks)
		TotalWeight += Tileset.m_aBlockWeights[Block];

	CUIRect Row;
	View.HSplitTop(14.0f, &Row, &View);
	pThis->Ui()->DoLabel(&Row, "Share of each block", 10.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollbarThickness = 10.0f;
	ScrollParams.m_ScrollbarMargin = 2.0f;
	ScrollParams.m_ScrollUnit = 40.0f;
	pThis->m_PercentScrollRegion.Begin(&View, &ScrollParams);

	for(const int Block : vBlocks)
	{
		View.HSplitTop(18.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		if(!pThis->m_PercentScrollRegion.AddRect(Row))
			continue;

		CUIRect Preview, Value, Unit;
		Row.VSplitLeft(18.0f, &Preview, &Row);
		Row.VSplitLeft(6.0f, nullptr, &Row);
		Row.VSplitRight(14.0f, &Value, &Unit);

		Preview.Draw(ColorRGBA(0.1f, 0.1f, 0.1f, 1.0f), IGraphics::CORNER_NONE, 0.0f);
		pThis->Graphics()->WrapClamp();
		pThis->Graphics()->TextureSet(pThis->Map()->m_vpImages[Image]->m_Texture);
		pThis->Graphics()->QuadsBegin();
		pThis->Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
		pThis->Graphics()->QuadsSetSubset((Block % 16) / 16.0f, (Block / 16) / 16.0f, (Block % 16 + 1) / 16.0f, (Block / 16 + 1) / 16.0f);
		const IGraphics::CQuadItem Quad(Preview.x, Preview.y, Preview.w, Preview.h);
		pThis->Graphics()->QuadsDrawTL(&Quad, 1);
		pThis->Graphics()->QuadsEnd();
		pThis->Graphics()->WrapNormal();

		const int Percent = TotalWeight > 0.0f ? (int)std::round(Tileset.m_aBlockWeights[Block] / TotalWeight * 100.0f) : 0;
		const int NewPercent = pThis->Editor()->UiDoValueSelector(&pThis->m_aPercentIds[Block], &Value, "", Percent, 0, 100, 1, 2.0f, "How much of the art uses this block. The other blocks are adjusted to make 100%. Hold shift to be more precise. Right click to edit as text.").m_Value;
		pThis->Ui()->DoLabel(&Unit, "%", 10.0f, TEXTALIGN_MC);

		if(NewPercent != Percent && vBlocks.size() > 1)
		{
			const float NumBlocks = (float)vBlocks.size();
			const float Share = NewPercent / 100.0f;
			const float OtherWeight = TotalWeight - Tileset.m_aBlockWeights[Block];
			const float Remaining = (1.0f - Share) * NumBlocks;
			for(const int Other : vBlocks)
			{
				if(Other != Block)
					Tileset.m_aBlockWeights[Other] = OtherWeight > 0.0f ? Tileset.m_aBlockWeights[Other] * Remaining / OtherWeight : Remaining / (NumBlocks - 1.0f);
			}
			Tileset.m_aBlockWeights[Block] = Share * NumBlocks;
			TotalWeight = NumBlocks;
			pThis->m_Dirty = true;
			pThis->m_TilesetsChanged = true;
		}
	}
	pThis->m_PercentScrollRegion.End();
	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditorPixelArt::PopupWindow(void *pContext, CUIRect View, bool Active)
{
	CEditorPixelArt *pThis = static_cast<CEditorPixelArt *>(pContext);
	CEditor *pEditor = pThis->Editor();

	CUIRect Row;
	View.HSplitTop(18.0f, &Row, &View);
	pThis->Ui()->DoLabel(&Row, "Pixel art from image", 15.0f, TEXTALIGN_MC);
	View.HSplitTop(6.0f, nullptr, &View);

	CUIRect Bottom;
	View.HSplitBottom(16.0f, &View, &Bottom);
	View.HSplitBottom(4.0f, &View, nullptr);

	CUIRect Left, Status;
	View.VSplitLeft(200.0f, &Left, &View);
	View.VSplitLeft(8.0f, nullptr, &View);

	// settings
	CUIRect Quads, Blocks, Graphic;
	Left.HSplitTop(16.0f, &Row, &Left);
	Row.VSplitLeft(Row.w / 3.0f, &Quads, &Row);
	Row.VSplitMid(&Blocks, &Graphic);
	if(pEditor->DoButton_Ex(&pThis->m_QuadsButtonId, "Quads", !pThis->m_BlocksMode && !pThis->m_GraphicMode, &Quads, BUTTONFLAG_LEFT, "Make the art of one layer with as few quads as possible, every quad is the largest box of one color.", IGraphics::CORNER_L))
	{
		pThis->m_BlocksMode = false;
		pThis->m_GraphicMode = false;
		pThis->m_Dirty = true;
	}
	if(pEditor->DoButton_Ex(&pThis->m_BlocksButtonId, "Blocks", pThis->m_BlocksMode && !pThis->m_GraphicMode, &Blocks, BUTTONFLAG_LEFT, "Make the art of tile layers, one for every tileset or color.", IGraphics::CORNER_NONE))
	{
		pThis->m_BlocksMode = true;
		pThis->m_GraphicMode = false;
		pThis->m_Dirty = true;
	}
	if(pEditor->DoButton_Ex(&pThis->m_GraphicButtonId, "Graphic", pThis->m_GraphicMode, &Graphic, BUTTONFLAG_LEFT, "The image as it is, not pixelated and without quads: new tilesets are made from it and tile layers show it. Width and height are in tiles.", IGraphics::CORNER_R))
	{
		pThis->m_GraphicMode = true;
		pThis->m_BlocksMode = false;
		pThis->m_Dirty = true;
	}
	Left.HSplitTop(4.0f, nullptr, &Left);

	enum
	{
		PROP_WIDTH = 0,
		PROP_HEIGHT,
		PROP_KEEP_ASPECT,
		PROP_PIXELATE,
		PROP_MAX_COLORS,
	};
	const int MaxColorsLimit = pThis->m_BlocksMode ? MAX_BLOCK_LAYERS : MAX_QUAD_COLORS;
	CProperty aCommonProps[] = {
		{"Width", pThis->m_Width, PROPTYPE_INT, 1, MAX_RESOLUTION},
		{"Height", pThis->m_Height, PROPTYPE_INT, 1, MAX_RESOLUTION},
		{"Keep aspect", pThis->m_KeepAspect, PROPTYPE_BOOL, 0, 1},
		{"Pixelate", pThis->m_Pixelate, PROPTYPE_INT, 1, 32},
		{"Max colors", std::min(pThis->m_MaxColors, MaxColorsLimit), PROPTYPE_INT, 1, MaxColorsLimit},
		{nullptr},
	};
	int NewVal = 0;
	const int Prop = pEditor->DoProperties(&Left, aCommonProps, pThis->m_aCommonPropIds, &NewVal);
	const float Aspect = (float)pThis->m_SourceWidth / pThis->m_SourceHeight;
	if(Prop == PROP_WIDTH)
	{
		pThis->m_Width = NewVal;
		if(pThis->m_KeepAspect)
			pThis->m_Height = std::clamp((int)std::round(NewVal / Aspect), 1, (int)MAX_RESOLUTION);
	}
	else if(Prop == PROP_HEIGHT)
	{
		pThis->m_Height = NewVal;
		if(pThis->m_KeepAspect)
			pThis->m_Width = std::clamp((int)std::round(NewVal * Aspect), 1, (int)MAX_RESOLUTION);
	}
	else if(Prop == PROP_KEEP_ASPECT)
	{
		pThis->m_KeepAspect = NewVal != 0;
		if(pThis->m_KeepAspect)
			pThis->m_Height = std::clamp((int)std::round(pThis->m_Width / Aspect), 1, (int)MAX_RESOLUTION);
	}
	else if(Prop == PROP_PIXELATE)
		pThis->m_Pixelate = NewVal;
	else if(Prop == PROP_MAX_COLORS)
		pThis->m_MaxColors = NewVal;
	if(Prop >= 0)
		pThis->m_Dirty = true;

	if(pThis->m_GraphicMode)
	{
		CProperty aGraphicProps[] = {
			{"Tile pixels", pThis->m_GraphicTilePx, PROPTYPE_INT, 8, 128},
			{"Merge similar", pThis->m_GraphicMerge, PROPTYPE_BOOL, 0, 1},
			{nullptr},
		};
		const int GraphicProp = pEditor->DoProperties(&Left, aGraphicProps, pThis->m_aGraphicPropIds, &NewVal);
		if(GraphicProp == 0)
			pThis->m_GraphicTilePx = NewVal;
		else if(GraphicProp == 1)
			pThis->m_GraphicMerge = NewVal != 0;
		if(GraphicProp >= 0)
		{
			pThis->m_Dirty = true;
			pThis->SaveSettings();
		}
		Left.HSplitTop(4.0f, nullptr, &Left);
		Left.HSplitTop(16.0f, &Row, &Left);
		if(pEditor->DoButton_Editor(&pThis->m_FillMapButtonId, "Fill whole map", 0, &Row, BUTTONFLAG_LEFT, "Make the graphic as big as the whole map (with keep aspect it fits inside the map).") && pEditor->Map()->m_pGameLayer)
		{
			const int MapW = std::min(pEditor->Map()->m_pGameLayer->m_Width, (int)MAX_RESOLUTION);
			const int MapH = std::min(pEditor->Map()->m_pGameLayer->m_Height, (int)MAX_RESOLUTION);
			pThis->m_Width = MapW;
			pThis->m_Height = MapH;
			if(pThis->m_KeepAspect)
			{
				pThis->m_Height = std::clamp((int)std::round(MapW / Aspect), 1, MapH);
				pThis->m_Width = std::clamp((int)std::round(pThis->m_Height * Aspect), 1, MapW);
			}
			pThis->m_Dirty = true;
		}
	}
	else if(pThis->m_BlocksMode)
	{
		CProperty aModeProps[] = {
			{"Auto colors", pThis->m_AutoColors, PROPTYPE_BOOL, 0, 1},
			{nullptr},
		};
		if(pEditor->DoProperties(&Left, aModeProps, pThis->m_aModePropIds, &NewVal) == 0)
		{
			pThis->m_AutoColors = NewVal != 0;
			pThis->m_Dirty = true;
		}
		Left.HSplitTop(6.0f, nullptr, &Left);
		pThis->RenderTilesetList(Left);

		CUIRect Editor;
		View.VSplitLeft(216.0f, &Editor, &View);
		View.VSplitLeft(8.0f, nullptr, &View);
		pThis->RenderTilesetEditor(Editor);
	}
	else
	{
		CProperty aModeProps[] = {
			{"Pixel size", pThis->m_QuadSize, PROPTYPE_INT, 1, 1024},
			{nullptr},
		};
		if(pEditor->DoProperties(&Left, aModeProps, pThis->m_aModePropIds, &NewVal) == 0)
		{
			pThis->m_QuadSize = NewVal;
			pThis->SaveSettings();
		}
	}

	if(pThis->m_Dirty)
		pThis->Process();
	if(pThis->m_TilesetsChanged && pThis->Ui()->ActiveItem() == nullptr)
	{
		pThis->SaveTilesets();
		pThis->m_TilesetsChanged = false;
	}

	// preview and result
	View.HSplitBottom(13.0f, &View, &Status);
	View.HSplitBottom(2.0f, &View, nullptr);
	pThis->RenderPreview(View);
	pThis->Ui()->DoLabel(&Status, pThis->m_aStatus, 10.0f, TEXTALIGN_MC);

	CUIRect Cancel, Create, PreviewButton;
	Bottom.VSplitLeft(110.0f, &Cancel, &Bottom);
	Bottom.VSplitRight(110.0f, &Bottom, &Create);
	Bottom.VMargin((Bottom.w - 140.0f) / 2.0f, &PreviewButton);
	if(pEditor->DoButton_Editor(&pThis->m_CancelButtonId, "Cancel", 0, &Cancel, BUTTONFLAG_LEFT, nullptr))
		return CUi::POPUP_CLOSE_CURRENT;
	if(pEditor->DoButton_Editor(&pThis->m_PreviewButtonId, "Preview size in map", pThis->m_vSource.empty() ? -1 : 0, &PreviewButton, BUTTONFLAG_LEFT, "See how big the art will be in the map. There shift+mouse wheel makes it bigger or smaller, a click comes back here.") && !pThis->m_vSource.empty())
	{
		pThis->m_Previewing = true;
		pEditor->OnDialogClose(); // the file browser of the import stays open behind the window otherwise
		const vec2 Size = pThis->ArtSize();
		pEditor->MapView()->SetWorldOffset(Size / 2.0f);
		pEditor->MapView()->SetEditorOffset(vec2(0.0f, 0.0f));
		return CUi::POPUP_CLOSE_CURRENT;
	}
	const bool CanCreate = pThis->CanCreate();
	if(pEditor->DoButton_Editor(&pThis->m_CreateButtonId, "Create", CanCreate ? 0 : -1, &Create, BUTTONFLAG_LEFT, "Create the pixel art in a new group.") && CanCreate)
	{
		if(pThis->m_GraphicMode)
		{
			if(!pThis->CreateGraphic())
				return CUi::POPUP_KEEP_OPEN;
		}
		else
			pThis->Create();
		pThis->m_vSource.clear();
		pEditor->OnDialogClose();
		return CUi::POPUP_CLOSE_CURRENT;
	}

	return CUi::POPUP_KEEP_OPEN;
}
