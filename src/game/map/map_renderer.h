#ifndef GAME_MAP_MAP_RENDERER_H
#define GAME_MAP_MAP_RENDERER_H

#include <engine/map.h>

#include <game/layers.h>
#include <game/map/render_component.h>
#include <game/map/render_layer.h>

typedef std::function<void(int GroupId, int NumGroups, int LayerId, int NumLayers)> FCallbackMapRendererInit;

class CMapRenderer : public CRenderComponent
{
public:
	CMapRenderer() = default;
	CMapRenderer(CMapRenderer &&Other) noexcept { *this = std::move(Other); }
	CMapRenderer &operator=(CMapRenderer &&Other) noexcept;

	void Clear();
	void Load(ERenderType Type, CLayers *pLayers, IMapImages *pMapImages, const IEnvelopeEval *pEnvelopeEval, std::optional<FCallbackMapRendererInit> CallbackMapRendererInitOptional);
	// TexStudio: incremental load for the staged map swap: build a few render layers per frame
	// beside the live renderer so the swap itself is a pointer flip. LoadStep returns true when done.
	void BeginLoad(ERenderType Type, CLayers *pLayers, IMapImages *pMapImages, const IEnvelopeEval *pEnvelopeEval, std::optional<FCallbackMapRendererInit> CallbackMapRendererInitOptional);
	bool LoadStep(int MaxLayers);
	bool IsLoading() const { return m_Loading; }
	void Render(const CRenderLayerParams &Params);

	// TexStudio: staged map swap, changed-only apply. Create one render layer (already OnInit+Init)
	// for the given group/layer of pLayers, reading data from pDataMap (the staged map) while the
	// layer item comes from pLayers (live items, updated in place at swap). Returns nullptr when
	// this renderer does not contain that layer (background/foreground split, sound layers, ...).
	std::unique_ptr<CRenderLayer> CreateLayer(ERenderType Type, CLayers *pLayers, IMap *pDataMap, IMapImages *pMapImages, int GroupId, int LayerId);
	// Replace the render layer for group/layer with a prebuilt one; returns the old layer (caller
	// unloads/deletes it) or nullptr when there was none (the prebuilt one is then discarded).
	std::unique_ptr<CRenderLayer> ReplaceLayer(int GroupId, int LayerId, std::unique_ptr<CRenderLayer> pNewLayer);
	bool HasLayer(int GroupId, int LayerId) const;
	void RefreshTextures();
	void SetMap(IMap *pMap);
	// TexStudio: staged map swap helpers
	void RebindLayer(int GroupId, int LayerId, CLayers *pLayers, IMap *pMap, IMapImages *pMapImages);
	void RebindAll(CLayers *pLayers, IMap *pMap, IMapImages *pMapImages);
	void SetEnvelopeEval(const IEnvelopeEval *pEnvelopeEval);
	void RefreshEnvelopeExtrema(IMap *pMap);
	bool HasEnvelopeManager() const { return m_pEnvelopeManager != nullptr; }

private:
	int GetLayerType(const CMapItemLayer *pLayer) const;
	std::unique_ptr<CRenderLayer> CreateLayerInternal(CLayers *pLayers, IMap *pDataMap, IMapImages *pMapImages, int GroupId, int LayerId, const std::optional<FCallbackLayerInit> &CallbackLayerInitOptional);

	std::vector<std::unique_ptr<CRenderLayer>> m_vpRenderLayers;
	std::shared_ptr<CEnvelopeManager> m_pEnvelopeManager;

	// incremental load state
	bool m_Loading = false;
	ERenderType m_LoadType = ERenderType::RENDERTYPE_FULL_DESIGN;
	CLayers *m_pLoadLayers = nullptr;
	IMapImages *m_pLoadImages = nullptr;
	std::optional<FCallbackMapRendererInit> m_LoadCallback;
	int m_LoadGroup = 0;
	int m_LoadLayer = 0;
	bool m_LoadPassedGameLayer = false;
	std::unique_ptr<CRenderLayer> m_pLoadGroupLayer;
};

#endif
