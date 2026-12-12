/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_MAPIMAGES_H
#define GAME_CLIENT_COMPONENTS_MAPIMAGES_H

#include <engine/console.h>
#include <engine/graphics.h>

#include <vector>

#include <game/client/component.h>
#include <game/map/render_interfaces.h>
#include <game/mapitems.h>

enum EMapImageModType
{
	MAP_IMAGE_MOD_TYPE_DDNET = 0,
	MAP_IMAGE_MOD_TYPE_DDRACE,
	MAP_IMAGE_MOD_TYPE_RACE,
	MAP_IMAGE_MOD_TYPE_BLOCKWORLDS,
	MAP_IMAGE_MOD_TYPE_FNG,
	MAP_IMAGE_MOD_TYPE_VANILLA,
	MAP_IMAGE_MOD_TYPE_FDDRACE,

	MAP_IMAGE_MOD_TYPE_COUNT,
};

constexpr const char *const gs_apModEntitiesNames[] = {
	"ddnet",
	"ddrace",
	"race",
	"blockworlds",
	"fng",
	"vanilla",
	"f-ddrace",
};

class CMapImages : public CComponent, public IMapImages
{
	friend class CBackground;
	friend class CMenuBackground;

	IGraphics::CTextureHandle m_aTextures[MAX_MAPIMAGES];
	int m_Count;
	// TexStudio: what each texture was made from (pixels hash or the mapres name, size, load flags), so a map loaded
	// again keeps the textures of the images that didn't change instead of making them again
	uint64_t m_aTexKey[MAX_MAPIMAGES] = {};

	char m_aEntitiesPath[IO_MAX_PATH_LENGTH];

public:
	CMapImages();
	int Sizeof() const override { return sizeof(*this); }

	IGraphics::CTextureHandle Get(int Index) const override { return m_aTextures[Index]; }
	int Num() const override { return m_Count; }

	void OnMapLoadImpl(class CLayers *pLayers, class IMap *pMap);
	void OnMapLoad() override;
	// TexStudio: staged map swap: adopt one pre-uploaded texture (changed image, same structure)
	void AdoptStagedTexture(int Index, IGraphics::CTextureHandle Texture, uint64_t Key);
	// ... or a whole pre-uploaded set (structural change); old textures not in the set are unloaded
	void AdoptStagedTextures(const std::vector<IGraphics::CTextureHandle> &vTextures, const std::vector<uint64_t> &vKeys, int Count);
	uint64_t TextureKey(int Index) const { return Index >= 0 && Index < MAX_MAPIMAGES ? m_aTexKey[Index] : 0; }
	// TexStudio: staged map swap texture preparation uses the same keys/load flags as OnMapLoadImpl
	int StagedTextureLoadFlag(int UsageFlag) const;
	static uint64_t StagedEmbeddedTextureKey(int Width, int Height, int LoadFlag, const void *pData, size_t Size);
	static uint64_t StagedExternalTextureKey(const char *pPath, int LoadFlag);
	void OnInit() override;
	void Unload();
	void LoadBackground(class CLayers *pLayers, class IMap *pMap);

	// DDRace
	IGraphics::CTextureHandle GetEntities(EMapImageEntityLayerType EntityLayerType) override;
	IGraphics::CTextureHandle GetSpeedupArrow() override;
	IGraphics::CTextureHandle GetTuneColors() override;

	IGraphics::CTextureHandle GetOverlayBottom() override;
	IGraphics::CTextureHandle GetOverlayTop() override;
	IGraphics::CTextureHandle GetOverlayCenter() override;

	void SetTextureScale(int Scale);
	int GetTextureScale() const;

	void ChangeEntitiesPath(const char *pPath);

private:
	bool m_aEntitiesIsLoaded[MAP_IMAGE_MOD_TYPE_COUNT * 2];
	bool m_SpeedupArrowIsLoaded;
	bool m_TuneColorsIsLoaded;
	IGraphics::CTextureHandle m_aaEntitiesTextures[MAP_IMAGE_MOD_TYPE_COUNT * 2][MAP_IMAGE_ENTITY_LAYER_TYPE_COUNT];
	IGraphics::CTextureHandle m_SpeedupArrowTexture;
	IGraphics::CTextureHandle m_TuneColorMapTexture;
	IGraphics::CTextureHandle m_OverlayBottomTexture;
	IGraphics::CTextureHandle m_OverlayTopTexture;
	IGraphics::CTextureHandle m_OverlayCenterTexture;
	int m_TextureScale;

	static void ConchainClTextEntitiesSize(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData);
	void InitOverlayTextures();
	IGraphics::CTextureHandle UploadEntityLayerText(int TextureSize, int MaxWidth, int YOffset);
	void UpdateEntityLayerText(CImageInfo &TextImage, int TextureSize, int MaxWidth, int YOffset, int NumbersPower, int MaxNumber = -1);
};

#endif
