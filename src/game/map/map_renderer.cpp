#include "map_renderer.h"

#include <base/dbg.h>
#include <base/log.h>

#include <engine/graphics.h>

#include <game/map/envelope_manager.h>

const int LAYER_DEFAULT_TILESET = -1;

CMapRenderer &CMapRenderer::operator=(CMapRenderer &&Other) noexcept
{
	if(this != &Other)
	{
		Clear();
		CRenderComponent::OnInit(&Other);
		m_vpRenderLayers = std::move(Other.m_vpRenderLayers);
		m_pEnvelopeManager = std::move(Other.m_pEnvelopeManager);
		m_Loading = Other.m_Loading;
		m_LoadType = Other.m_LoadType;
		m_pLoadLayers = Other.m_pLoadLayers;
		m_pLoadImages = Other.m_pLoadImages;
		m_LoadCallback = std::move(Other.m_LoadCallback);
		m_LoadGroup = Other.m_LoadGroup;
		m_LoadLayer = Other.m_LoadLayer;
		m_LoadPassedGameLayer = Other.m_LoadPassedGameLayer;
		m_pLoadGroupLayer = std::move(Other.m_pLoadGroupLayer);
		Other.m_Loading = false;
	}
	return *this;
}

void CMapRenderer::Clear()
{
	for(auto &pLayer : m_vpRenderLayers)
		pLayer->Unload();
	m_vpRenderLayers.clear();
	m_Loading = false;
	m_pLoadGroupLayer = nullptr;
}

std::unique_ptr<CRenderLayer> CMapRenderer::CreateLayerInternal(CLayers *pLayers, IMap *pDataMap, IMapImages *pMapImages, int GroupId, int LayerId, const std::optional<FCallbackLayerInit> &CallbackLayerInitOptional)
{
	CMapItemGroup *pGroup = pLayers->GetGroup(GroupId);
	CMapItemLayer *pLayer = pLayers->GetLayer(pGroup->m_StartLayer + LayerId);
	const int LayerType = GetLayerType(pLayer);
	std::unique_ptr<CRenderLayer> pRenderLayer;
	if(pLayer->m_Type == LAYERTYPE_TILES)
	{
		CMapItemLayerTilemap *pTileLayer = (CMapItemLayerTilemap *)pLayer;
		switch(LayerType)
		{
		case LAYER_DEFAULT_TILESET:
			pRenderLayer = std::make_unique<CRenderLayerTile>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_GAME:
			pRenderLayer = std::make_unique<CRenderLayerEntityGame>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_FRONT:
			pRenderLayer = std::make_unique<CRenderLayerEntityFront>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_TELE:
			pRenderLayer = std::make_unique<CRenderLayerEntityTele>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_SPEEDUP:
			pRenderLayer = std::make_unique<CRenderLayerEntitySpeedup>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_SWITCH:
			pRenderLayer = std::make_unique<CRenderLayerEntitySwitch>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		case LAYER_TUNE:
			pRenderLayer = std::make_unique<CRenderLayerEntityTune>(GroupId, LayerId, pLayer->m_Flags, pTileLayer);
			break;
		default:
			dbg_assert_failed("Unknown LayerType %d", LayerType);
		}
	}
	else if(pLayer->m_Type == LAYERTYPE_QUADS)
	{
		CMapItemLayerQuads *pQLayer = (CMapItemLayerQuads *)pLayer;
		pRenderLayer = std::make_unique<CRenderLayerQuads>(GroupId, LayerId, pLayer->m_Flags, pQLayer);
	}
	if(pRenderLayer)
	{
		std::optional<FCallbackLayerInit> Callback = CallbackLayerInitOptional;
		pRenderLayer->OnInit(Graphics(), TextRender(), RenderMap(), m_pEnvelopeManager, pDataMap, pMapImages, Callback);
		if(pRenderLayer->IsValid())
		{
			pRenderLayer->Init();
			return pRenderLayer;
		}
	}
	return nullptr;
}

void CMapRenderer::BeginLoad(ERenderType Type, CLayers *pLayers, IMapImages *pMapImages, const IEnvelopeEval *pEnvelopeEval, std::optional<FCallbackMapRendererInit> CallbackMapRendererInitOptional)
{
	Clear();
	m_pEnvelopeManager = std::make_shared<CEnvelopeManager>(pEnvelopeEval, pLayers->Map());
	m_Loading = true;
	m_LoadType = Type;
	m_pLoadLayers = pLayers;
	m_pLoadImages = pMapImages;
	m_LoadCallback = CallbackMapRendererInitOptional;
	m_LoadGroup = 0;
	m_LoadLayer = 0;
	m_LoadPassedGameLayer = false;
	m_pLoadGroupLayer = nullptr;
}

bool CMapRenderer::LoadStep(int MaxLayers)
{
	if(!m_Loading)
		return true;
	int Built = 0;
	while(m_LoadGroup < m_pLoadLayers->NumGroups())
	{
		CMapItemGroup *pGroup = m_pLoadLayers->GetGroup(m_LoadGroup);
		if(m_LoadLayer == 0)
		{
			m_pLoadGroupLayer = std::make_unique<CRenderLayerGroup>(m_LoadGroup, pGroup);
			std::optional<FCallbackLayerInit> CallbackLayerInitOptional;
			if(m_LoadCallback.has_value())
			{
				const int GroupId = m_LoadGroup;
				const int NumLayers = pGroup->m_NumLayers;
				CallbackLayerInitOptional = [this, GroupId, NumLayers](int LayerGroupId, int LayerId) {
					(*m_LoadCallback)(LayerGroupId, m_pLoadLayers->NumGroups(), LayerId, NumLayers);
				};
				(void)GroupId;
			}
			m_pLoadGroupLayer->OnInit(Graphics(), TextRender(), RenderMap(), m_pEnvelopeManager, m_pLoadLayers->Map(), m_pLoadImages, CallbackLayerInitOptional);
			if(!m_pLoadGroupLayer->IsValid())
			{
				log_error("map_renderer", "error group was null, group number = %d, total groups = %d", m_LoadGroup, m_pLoadLayers->NumGroups());
				log_error("map_renderer", "this is here to prevent a crash but the source of this is unknown, please report this for it to get fixed");
				log_error("map_renderer", "we need mapname and crc and the map that caused this if possible, and anymore info you think is relevant");
				m_pLoadGroupLayer = nullptr;
				m_LoadGroup++;
				continue;
			}
		}
		bool GroupDone = true;
		while(m_LoadLayer < pGroup->m_NumLayers)
		{
			if(Built >= MaxLayers)
			{
				GroupDone = false;
				break;
			}
			const int LayerId = m_LoadLayer++;
			CMapItemLayer *pLayer = m_pLoadLayers->GetLayer(pGroup->m_StartLayer + LayerId);
			const int LayerType = GetLayerType(pLayer);
			m_LoadPassedGameLayer |= LayerType == LAYER_GAME;
			if(m_LoadType == ERenderType::RENDERTYPE_BACKGROUND_FORCE || m_LoadType == ERenderType::RENDERTYPE_BACKGROUND)
			{
				if(m_LoadPassedGameLayer)
				{
					m_Loading = false;
					m_pLoadGroupLayer = nullptr;
					return true;
				}
			}
			else if(m_LoadType == ERenderType::RENDERTYPE_FOREGROUND)
			{
				if(!m_LoadPassedGameLayer)
					continue;
			}
			if(m_pLoadGroupLayer)
				m_vpRenderLayers.push_back(std::move(m_pLoadGroupLayer));
			std::optional<FCallbackLayerInit> CallbackLayerInitOptional;
			if(m_LoadCallback.has_value())
			{
				const int NumLayers = pGroup->m_NumLayers;
				CallbackLayerInitOptional = [this, NumLayers](int LayerGroupId, int LayerId) {
					(*m_LoadCallback)(LayerGroupId, m_pLoadLayers->NumGroups(), LayerId, NumLayers);
				};
			}
			std::unique_ptr<CRenderLayer> pRenderLayer = CreateLayerInternal(m_pLoadLayers, m_pLoadLayers->Map(), m_pLoadImages, m_LoadGroup, LayerId, CallbackLayerInitOptional);
			if(pRenderLayer)
				m_vpRenderLayers.push_back(std::move(pRenderLayer));
			Built++;
		}
		if(!GroupDone)
			return false;
		m_LoadGroup++;
		m_LoadLayer = 0;
		m_pLoadGroupLayer = nullptr;
	}
	m_Loading = false;
	return true;
}

void CMapRenderer::Load(ERenderType Type, CLayers *pLayers, IMapImages *pMapImages, const IEnvelopeEval *pEnvelopeEval, std::optional<FCallbackMapRendererInit> CallbackMapRendererInitOptional)
{
	BeginLoad(Type, pLayers, pMapImages, pEnvelopeEval, CallbackMapRendererInitOptional);
	while(!LoadStep(1024))
	{
	}
}

std::unique_ptr<CRenderLayer> CMapRenderer::CreateLayer(ERenderType Type, CLayers *pLayers, IMap *pDataMap, IMapImages *pMapImages, int GroupId, int LayerId)
{
	if(GroupId < 0 || GroupId >= pLayers->NumGroups())
		return nullptr;
	CMapItemGroup *pGroup = pLayers->GetGroup(GroupId);
	if(LayerId < 0 || LayerId >= pGroup->m_NumLayers)
		return nullptr;
	// respect the background/foreground split like Load does: find the game layer position
	if(Type == ERenderType::RENDERTYPE_BACKGROUND || Type == ERenderType::RENDERTYPE_BACKGROUND_FORCE || Type == ERenderType::RENDERTYPE_FOREGROUND)
	{
		bool PassedGameLayer = false;
		bool Included = false;
		for(int g = 0; g < pLayers->NumGroups() && !Included; g++)
		{
			CMapItemGroup *pG = pLayers->GetGroup(g);
			for(int l = 0; l < pG->m_NumLayers; l++)
			{
				const int LayerType = GetLayerType(pLayers->GetLayer(pG->m_StartLayer + l));
				PassedGameLayer |= LayerType == LAYER_GAME;
				if(g == GroupId && l == LayerId)
				{
					Included = Type == ERenderType::RENDERTYPE_FOREGROUND ? PassedGameLayer : !PassedGameLayer;
					break;
				}
			}
		}
		if(!Included)
			return nullptr;
	}
	return CreateLayerInternal(pLayers, pDataMap, pMapImages, GroupId, LayerId, std::nullopt);
}

std::unique_ptr<CRenderLayer> CMapRenderer::ReplaceLayer(int GroupId, int LayerId, std::unique_ptr<CRenderLayer> pNewLayer)
{
	for(auto It = m_vpRenderLayers.begin(); It != m_vpRenderLayers.end(); ++It)
	{
		if(!(*It)->IsGroup() && (*It)->GetGroup() == GroupId && (*It)->GetLayer() == LayerId)
		{
			std::unique_ptr<CRenderLayer> pOld = std::move(*It);
			if(pNewLayer)
				*It = std::move(pNewLayer);
			else
				m_vpRenderLayers.erase(It); // TexStudio: the layer became a sound/invalid layer
			return pOld;
		}
	}
	return nullptr;
}

bool CMapRenderer::HasLayer(int GroupId, int LayerId) const
{
	for(const auto &pLayer : m_vpRenderLayers)
		if(!pLayer->IsGroup() && pLayer->GetGroup() == GroupId && pLayer->GetLayer() == LayerId)
			return true;
	return false;
}

void CMapRenderer::RefreshTextures()
{
	for(auto &pLayer : m_vpRenderLayers)
		pLayer->RefreshTexture();
}

void CMapRenderer::SetMap(IMap *pMap)
{
	for(auto &pLayer : m_vpRenderLayers)
		pLayer->SetMap(pMap);
}

void CMapRenderer::RebindLayer(int GroupId, int LayerId, CLayers *pLayers, IMap *pMap, IMapImages *pMapImages)
{
	if(GroupId < 0 || GroupId >= pLayers->NumGroups())
		return;
	CMapItemGroup *pGroup = pLayers->GetGroup(GroupId);
	CMapItemLayer *pLayer = LayerId >= 0 && LayerId < pGroup->m_NumLayers ? pLayers->GetLayer(pGroup->m_StartLayer + LayerId) : nullptr;
	for(auto &pRenderLayer : m_vpRenderLayers)
	{
		if(pRenderLayer->GetGroup() != GroupId)
			continue;
		if(pRenderLayer->IsGroup())
			pRenderLayer->Rebind(pMap, pMapImages, pGroup, nullptr);
		else if(pRenderLayer->GetLayer() == LayerId && pLayer != nullptr)
			pRenderLayer->Rebind(pMap, pMapImages, pGroup, pLayer);
	}
}

void CMapRenderer::RebindAll(CLayers *pLayers, IMap *pMap, IMapImages *pMapImages)
{
	for(auto &pRenderLayer : m_vpRenderLayers)
	{
		const int GroupId = pRenderLayer->GetGroup();
		if(GroupId < 0 || GroupId >= pLayers->NumGroups())
			continue;
		CMapItemGroup *pGroup = pLayers->GetGroup(GroupId);
		if(pRenderLayer->IsGroup())
			pRenderLayer->Rebind(pMap, pMapImages, pGroup, nullptr);
		else if(pRenderLayer->GetLayer() >= 0 && pRenderLayer->GetLayer() < pGroup->m_NumLayers)
			pRenderLayer->Rebind(pMap, pMapImages, pGroup, pLayers->GetLayer(pGroup->m_StartLayer + pRenderLayer->GetLayer()));
	}
}

void CMapRenderer::SetEnvelopeEval(const IEnvelopeEval *pEnvelopeEval)
{
	if(m_pEnvelopeManager)
		m_pEnvelopeManager->SetEnvelopeEval(pEnvelopeEval);
}

void CMapRenderer::RefreshEnvelopeExtrema(IMap *pMap)
{
	if(m_pEnvelopeManager)
		m_pEnvelopeManager->RefreshExtrema(pMap);
}

void CMapRenderer::Render(const CRenderLayerParams &Params)
{
	CScreenRect ScreenRect = Graphics()->GetScreen();

	bool DoRenderGroup = true;
	for(auto &pRenderLayer : m_vpRenderLayers)
	{
		if(pRenderLayer->IsGroup())
			DoRenderGroup = pRenderLayer->DoRender(Params);

		if(!DoRenderGroup)
			continue;

		if(pRenderLayer->DoRender(Params))
			pRenderLayer->Render(Params);
	}

	// Reset clip from last group
	Graphics()->ClipDisable();

	// don't reset screen on background
	if(Params.m_RenderType != ERenderType::RENDERTYPE_BACKGROUND && Params.m_RenderType != ERenderType::RENDERTYPE_BACKGROUND_FORCE)
	{
		// reset the screen like it was before
		Graphics()->MapScreen(ScreenRect);
	}
	else
	{
		// reset the screen to the default interface
		Graphics()->MapScreenToInterface(Params.m_Center.x, Params.m_Center.y, Params.m_Zoom);
	}
}

int CMapRenderer::GetLayerType(const CMapItemLayer *pLayer) const
{
	if(pLayer->m_Type != LAYERTYPE_TILES)
		return LAYER_DEFAULT_TILESET;

	// Physics layers must be determined by their flags instead of by comparing them with the
	// layers of CLayers, which only knows the last physics layer of each type, as design tiles
	// layers use the data index which is neither used nor validated for physics layers.
	const int Flags = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer)->m_Flags;
	if(Flags & TILESLAYERFLAG_GAME)
		return LAYER_GAME;
	else if(Flags & TILESLAYERFLAG_FRONT)
		return LAYER_FRONT;
	else if(Flags & TILESLAYERFLAG_SWITCH)
		return LAYER_SWITCH;
	else if(Flags & TILESLAYERFLAG_TELE)
		return LAYER_TELE;
	else if(Flags & TILESLAYERFLAG_SPEEDUP)
		return LAYER_SPEEDUP;
	else if(Flags & TILESLAYERFLAG_TUNE)
		return LAYER_TUNE;
	return LAYER_DEFAULT_TILESET;
}
