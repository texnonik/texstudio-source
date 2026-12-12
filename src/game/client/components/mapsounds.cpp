#include "mapsounds.h"

#include <base/log.h>

#include <engine/demo.h>
#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/sound.h>

#include <game/client/components/camera.h>
#include <game/client/components/sounds.h>
#include <game/client/gameclient.h>
#include <game/layers.h>
#include <game/localization.h>
#include <game/mapitems.h>

CMapSounds::CMapSounds()
{
	m_Count = 0;
	for(int &Sound : m_aSounds)
		Sound = -1;
}

// TexStudio: identity of a map sound: external flag + name + (embedded: size and
// a hash of the opus data). Equal key = the same sound, so the already decoded
// sample - and every voice playing it - can be kept across a save/reload/swap
// instead of stopping, unloading and re-decoding it (the silence after saving).
uint64_t CMapSounds::ComputeKey(IMap *pMap, const CMapItemSound *pSound)
{
	if(pMap == nullptr || pSound == nullptr)
		return 0;
	const char *pName = pMap->GetDataString(pSound->m_SoundName);
	if(pName == nullptr || pName[0] == '\0')
		return 0;
	uint64_t Hash = 1469598103934665603ull;
	const auto Mix = [&Hash](const void *pData, size_t Size) {
		const uint8_t *pBytes = static_cast<const uint8_t *>(pData);
		for(size_t i = 0; i < Size; i++)
		{
			Hash ^= pBytes[i];
			Hash *= 1099511628211ull;
		}
	};
	const int External = pSound->m_External != 0 ? 1 : 0;
	Mix(&External, sizeof(External));
	Mix(pName, str_length(pName) + 1);
	pMap->UnloadData(pSound->m_SoundName);
	if(!External)
	{
		const void *pData = pMap->GetData(pSound->m_SoundData);
		const int Size = pMap->GetDataSize(pSound->m_SoundData);
		if(pData == nullptr || Size <= 0)
			return 0;
		Mix(&Size, sizeof(Size));
		Mix(pData, (size_t)Size);
		pMap->UnloadData(pSound->m_SoundData);
	}
	return Hash != 0 ? Hash : 1;
}

void CMapSounds::Play(int Channel, int SoundId)
{
	if(!SoundEnabled())
		return;
	if(SoundId < 0 || SoundId >= m_Count)
		return;

	GameClient()->m_Sounds.PlaySample(Channel, m_aSounds[SoundId], 0, 1.0f);
}

void CMapSounds::PlayAt(int Channel, int SoundId, vec2 Position)
{
	if(!SoundEnabled())
		return;
	if(SoundId < 0 || SoundId >= m_Count)
		return;

	GameClient()->m_Sounds.PlaySampleAt(Channel, m_aSounds[SoundId], 0, 1.0f, Position);
}

void CMapSounds::StopAll()
{
	for(auto &Source : m_vSourceQueue)
	{
		Sound()->StopVoice(Source.m_Voice);
		Source.m_Voice = ISound::CVoiceHandle();
	}
}

void CMapSounds::OnMapLoad()
{
	IMap *pMap = GameClient()->Map();

	if(g_Config.m_ClWatchChild || !Sound()->IsSoundEnabled())
	{
		Clear();
		return; // TexStudio spectator helper: no sound
	}

	// TexStudio: do not Clear() first. A save reloads the same map: unchanged
	// sounds keep their decoded sample and their playing voices (music does not
	// disappear), only new/changed sounds are decoded, removed ones unloaded.
	int Start;
	int NewCount;
	pMap->GetType(MAPITEMTYPE_SOUND, &Start, &NewCount);
	NewCount = std::clamp<int>(NewCount, 0, MAX_MAPSOUNDS);

	int aOldSounds[MAX_MAPSOUNDS];
	uint64_t aOldKeys[MAX_MAPSOUNDS];
	bool aOldUsed[MAX_MAPSOUNDS] = {};
	for(int i = 0; i < MAX_MAPSOUNDS; i++)
	{
		aOldSounds[i] = i < m_Count ? m_aSounds[i] : -1;
		aOldKeys[i] = i < m_Count ? m_aKeys[i] : 0;
	}

	bool ShowWarning = false;
	for(int i = 0; i < NewCount; i++)
	{
		CMapItemSound *pSound = (CMapItemSound *)pMap->GetItem(Start + i);
		const uint64_t Key = ComputeKey(pMap, pSound);
		m_aKeys[i] = Key;
		m_aSounds[i] = -1;
		if(Key != 0)
		{
			for(int j = 0; j < m_Count; j++)
				if(!aOldUsed[j] && aOldKeys[j] == Key && aOldSounds[j] >= 0)
				{
					m_aSounds[i] = aOldSounds[j]; // same sound: keep sample and voices
					aOldUsed[j] = true;
					break;
				}
		}
		if(m_aSounds[i] >= 0)
			continue;

		const char *pName = pMap->GetDataString(pSound->m_SoundName);
		if(pName == nullptr || pName[0] == '\0')
		{
			if(pSound->m_External)
			{
				log_error("mapsounds", "Failed to load map sound %d: failed to load name.", i);
				ShowWarning = true;
				continue;
			}
			pName = "(error)";
		}

		if(pSound->m_External)
		{
			char aBuf[IO_MAX_PATH_LENGTH];
			str_format(aBuf, sizeof(aBuf), "mapres/%s.opus", pName);
			m_aSounds[i] = Sound()->LoadOpus(aBuf);
			pMap->UnloadData(pSound->m_SoundName);
		}
		else
		{
			const void *pData = pMap->GetData(pSound->m_SoundData);
			if(pData == nullptr)
			{
				log_error("mapsounds", "Failed to load map sound %d: failed to load data.", i);
				ShowWarning = true;
				continue;
			}
			const int SoundDataSize = pMap->GetDataSize(pSound->m_SoundData);
			m_aSounds[i] = Sound()->LoadOpusFromMem(pData, SoundDataSize, false, pName);
			pMap->UnloadData(pSound->m_SoundData);
		}
		ShowWarning = ShowWarning || m_aSounds[i] == -1;
	}
	for(int i = NewCount; i < MAX_MAPSOUNDS; i++)
	{
		m_aSounds[i] = -1;
		m_aKeys[i] = 0;
	}
	// unload samples of sounds that are gone or changed (stops only their voices)
	for(int j = 0; j < m_Count; j++)
		if(!aOldUsed[j] && aOldSounds[j] >= 0)
			Sound()->UnloadSample(aOldSounds[j]);
	m_Count = NewCount;
	if(ShowWarning)
	{
		Client()->AddWarning(SWarning(Localize("Some map sounds could not be loaded. Check the local console for details.")));
	}

	RebuildSourceQueue();
}

void CMapSounds::RebuildSourceQueue()
{
	// TexStudio: keep the playing voice of every source that is still there
	// with the same sample (same sound, position, delay, loop, shape...).
	// Before, this stopped ALL map sounds on every save/swap and re-enqueued
	// them at the round-time offset: delayed/non-looping sources then stayed
	// silent for their delay/remainder - "sound disappears for some time".
	std::vector<CSourceQueueEntry> vOld;
	vOld.swap(m_vSourceQueue);
	std::vector<bool> vOldUsed(vOld.size(), false);
	if(g_Config.m_ClWatchChild || !Sound()->IsSoundEnabled())
	{
		for(auto &Source : vOld)
			Sound()->StopVoice(Source.m_Voice);
		return;
	}
	for(int GroupIndex = 0; GroupIndex < Layers()->NumGroups(); GroupIndex++)
	{
		const CMapItemGroup *pGroup = Layers()->GetGroup(GroupIndex);
		if(!pGroup)
			continue;

		for(int LayerIndex = 0; LayerIndex < pGroup->m_NumLayers; LayerIndex++)
		{
			const CMapItemLayer *pLayer = Layers()->GetLayer(pGroup->m_StartLayer + LayerIndex);
			if(!pLayer)
				continue;
			if(pLayer->m_Type != LAYERTYPE_SOUNDS)
				continue;

			const CMapItemLayerSounds *pSoundLayer = reinterpret_cast<const CMapItemLayerSounds *>(pLayer);
			if(pSoundLayer->m_Version < 1 || pSoundLayer->m_Version > 2)
				continue;
			if(pSoundLayer->m_Sound < 0 || pSoundLayer->m_Sound >= m_Count || m_aSounds[pSoundLayer->m_Sound] == -1)
				continue;

			const CSoundSource *pSources = static_cast<CSoundSource *>(Layers()->Map()->GetDataSwapped(pSoundLayer->m_Data));
			if(!pSources)
				continue;

			const size_t NumSources = std::min((size_t)pSoundLayer->m_NumSources, (size_t)Layers()->Map()->GetDataSize(pSoundLayer->m_Data) / sizeof(CSoundSource));
			for(size_t SourceIndex = 0; SourceIndex < NumSources; SourceIndex++)
			{
				CSourceQueueEntry Source;
				Source.m_Sound = pSoundLayer->m_Sound;
				Source.m_SampleId = m_aSounds[pSoundLayer->m_Sound];
				Source.m_HighDetail = pLayer->m_Flags & LAYERFLAG_DETAIL;
				Source.m_pGroup = pGroup;
				Source.m_pSource = &pSources[SourceIndex];
				Source.m_SourceCopy = pSources[SourceIndex];
				// same sample + identical source = same playing sound: keep its voice
				for(size_t OldIndex = 0; OldIndex < vOld.size(); OldIndex++)
				{
					const CSourceQueueEntry &Old = vOld[OldIndex];
					if(vOldUsed[OldIndex] || !Old.m_Voice.IsValid() || Old.m_SampleId != Source.m_SampleId || Old.m_HighDetail != Source.m_HighDetail)
						continue;
					const CSoundSource &a = Old.m_SourceCopy;
					const CSoundSource &b = Source.m_SourceCopy;
					if(a.m_Position.x == b.m_Position.x && a.m_Position.y == b.m_Position.y && a.m_Loop == b.m_Loop && a.m_Pan == b.m_Pan &&
						a.m_TimeDelay == b.m_TimeDelay && a.m_Falloff == b.m_Falloff && a.m_PosEnv == b.m_PosEnv && a.m_PosEnvOffset == b.m_PosEnvOffset &&
						a.m_SoundEnv == b.m_SoundEnv && a.m_SoundEnvOffset == b.m_SoundEnvOffset && a.m_Shape.m_Type == b.m_Shape.m_Type &&
						a.m_Shape.m_Circle.m_Radius == b.m_Shape.m_Circle.m_Radius &&
						a.m_Shape.m_Rectangle.m_Width == b.m_Shape.m_Rectangle.m_Width && a.m_Shape.m_Rectangle.m_Height == b.m_Shape.m_Rectangle.m_Height)
					{
						Source.m_Voice = Old.m_Voice;
						vOldUsed[OldIndex] = true;
						break;
					}
				}
				m_vSourceQueue.push_back(Source);
			}
		}
	}
	// stop only the voices whose source is gone or whose sample changed
	for(size_t i = 0; i < vOld.size(); i++)
		if(!vOldUsed[i])
			Sound()->StopVoice(vOld[i].m_Voice);
}

void CMapSounds::AdoptStagedSounds(const std::vector<int> &vSounds, int Count, const std::vector<uint64_t> &vKeys)
{
	Count = std::clamp(Count, 0, (int)MAX_MAPSOUNDS);
	// TexStudio: no StopAll here anymore - unchanged samples keep playing.
	// Only samples that are not in the new set are unloaded (that stops just
	// their voices); RebuildSourceQueue keeps every unchanged source's voice.
	for(int i = 0; i < m_Count; i++)
	{
		bool Kept = false;
		for(int j = 0; j < Count && j < (int)vSounds.size(); j++)
			if(vSounds[j] >= 0 && vSounds[j] == m_aSounds[i])
				Kept = true;
		if(!Kept && m_aSounds[i] >= 0)
			Sound()->UnloadSample(m_aSounds[i]);
	}
	for(int i = 0; i < MAX_MAPSOUNDS; i++)
	{
		m_aSounds[i] = i < Count && i < (int)vSounds.size() ? vSounds[i] : -1;
		m_aKeys[i] = i < Count && i < (int)vKeys.size() ? vKeys[i] : 0;
	}
	m_Count = Count;
	RebuildSourceQueue();
}

void CMapSounds::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	const bool DemoPlayerPaused = GameClient()->IsDemoPlaybackPaused();

	// enqueue sounds
	for(auto &Source : m_vSourceQueue)
	{
		static float s_Time = 0.0f;
		if(GameClient()->m_Snap.m_pGameInfoObj)
		{
			s_Time = mix((Client()->PrevGameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick) / (float)Client()->GameTickSpeed(),
				(Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick) / (float)Client()->GameTickSpeed(),
				Client()->IntraGameTick(g_Config.m_ClDummy));
		}
		float Offset = s_Time - Source.m_pSource->m_TimeDelay;
		if(!DemoPlayerPaused && Offset >= 0.0f && g_Config.m_SndEnable && (g_Config.m_GfxHighDetail || !Source.m_HighDetail))
		{
			if(Source.m_Voice.IsValid())
			{
				// currently playing, set offset
				Sound()->SetVoiceTimeOffset(Source.m_Voice, Offset);
			}
			else
			{
				// need to enqueue
				int Flags = 0;
				if(Source.m_pSource->m_Loop)
					Flags |= ISound::FLAG_LOOP;
				if(!Source.m_pSource->m_Pan)
					Flags |= ISound::FLAG_NO_PANNING;

				Source.m_Voice = GameClient()->m_Sounds.PlaySampleAt(CSounds::CHN_MAPSOUND, m_aSounds[Source.m_Sound], Flags, 1.0f, vec2(fx2f(Source.m_pSource->m_Position.x), fx2f(Source.m_pSource->m_Position.y)));
				Sound()->SetVoiceTimeOffset(Source.m_Voice, Offset);
				Sound()->SetVoiceFalloff(Source.m_Voice, Source.m_pSource->m_Falloff / 255.0f);
				switch(Source.m_pSource->m_Shape.m_Type)
				{
				case CSoundShape::SHAPE_CIRCLE:
				{
					Sound()->SetVoiceCircle(Source.m_Voice, Source.m_pSource->m_Shape.m_Circle.m_Radius);
					break;
				}

				case CSoundShape::SHAPE_RECTANGLE:
				{
					Sound()->SetVoiceRectangle(Source.m_Voice, fx2f(Source.m_pSource->m_Shape.m_Rectangle.m_Width), fx2f(Source.m_pSource->m_Shape.m_Rectangle.m_Height));
					break;
				}
				};
			}
		}
		else
		{
			// stop voice
			Sound()->StopVoice(Source.m_Voice);
			Source.m_Voice = ISound::CVoiceHandle();
		}
	}

	const vec2 Center = GameClient()->m_Camera.m_Center;
	for(const auto &Source : m_vSourceQueue)
	{
		if(!Source.m_Voice.IsValid())
			continue;

		ColorRGBA Position = ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f);
		CEnvelopeState &EnvEvaluator = GameClient()->m_MapLayersBackground.EnvEvaluator();
		EnvEvaluator.EnvelopeEval(Source.m_pSource->m_PosEnvOffset, Source.m_pSource->m_PosEnv, Position, 2);

		float x = fx2f(Source.m_pSource->m_Position.x) + Position.r;
		float y = fx2f(Source.m_pSource->m_Position.y) + Position.g;

		x += Center.x * (1.0f - Source.m_pGroup->m_ParallaxX / 100.0f);
		y += Center.y * (1.0f - Source.m_pGroup->m_ParallaxY / 100.0f);

		x -= Source.m_pGroup->m_OffsetX;
		y -= Source.m_pGroup->m_OffsetY;

		Sound()->SetVoicePosition(Source.m_Voice, vec2(x, y));

		ColorRGBA Volume = ColorRGBA(1.0f, 0.0f, 0.0f, 0.0f);
		EnvEvaluator.EnvelopeEval(Source.m_pSource->m_SoundEnvOffset, Source.m_pSource->m_SoundEnv, Volume, 1);

		Sound()->SetVoiceVolume(Source.m_Voice, std::clamp(Volume.r, 0.0f, 1.0f));
	}
}

void CMapSounds::Clear()
{
	StopAll();
	// unload all samples
	m_vSourceQueue.clear();
	for(int i = 0; i < m_Count; i++)
	{
		Sound()->UnloadSample(m_aSounds[i]);
		m_aSounds[i] = -1;
		m_aKeys[i] = 0;
	}
	m_Count = 0;
}

void CMapSounds::OnStateChange(int NewState, int OldState)
{
	// TexStudio: CONNECTING/LOADING is also the same-map reload after a save:
	// keep samples and playing voices then (OnMapLoad reuses unchanged sounds
	// and stops the rest). Only really leaving (offline/quit) clears them -
	// clearing on every reload was part of the silence after saving.
	if(NewState == IClient::STATE_OFFLINE || NewState == IClient::STATE_QUITTING || NewState == IClient::STATE_RESTARTING)
		Clear();
}

bool CMapSounds::SoundEnabled()
{
	return g_Config.m_SndGame && g_Config.m_SndEnable;
}
