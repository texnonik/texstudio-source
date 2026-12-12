#ifndef GAME_CLIENT_COMPONENTS_MAPSOUNDS_H
#define GAME_CLIENT_COMPONENTS_MAPSOUNDS_H

#include <engine/sound.h>

#include <game/client/component.h>
#include <game/mapitems.h>

#include <vector>

class IMap;

class CMapSounds : public CComponent
{
	int m_aSounds[MAX_MAPSOUNDS];
	// TexStudio: identity of each loaded sample (name + external + embedded data hash),
	// so an unchanged sound is reused - and its playing voices kept - across a save/reload
	uint64_t m_aKeys[MAX_MAPSOUNDS] = {};
	int m_Count;

	class CSourceQueueEntry
	{
	public:
		int m_Sound;
		int m_SampleId = -1; // TexStudio: sample this voice plays, to keep it across a rebuild
		bool m_HighDetail;
		ISound::CVoiceHandle m_Voice;
		const CMapItemGroup *m_pGroup;
		const CSoundSource *m_pSource;
		CSoundSource m_SourceCopy = {}; // TexStudio: copy, the old map's data may be freed at swap time
	};
	std::vector<CSourceQueueEntry> m_vSourceQueue;
	void Clear();
	bool SoundEnabled();

public:
	CMapSounds();
	int Sizeof() const override { return sizeof(*this); }

	void Play(int Channel, int SoundId);
	void PlayAt(int Channel, int SoundId, vec2 Position);
	void StopAll();

	void OnMapLoad() override;
	// TexStudio: staged map swap: adopt pre-loaded samples and rebuild the source queue from the
	// (already swapped) live layers/map. Samples not in the new set are unloaded.
	void AdoptStagedSounds(const std::vector<int> &vSounds, int Count, const std::vector<uint64_t> &vKeys);
	void RebuildSourceQueue();
	int Count() const { return m_Count; }
	uint64_t Key(int Index) const { return Index >= 0 && Index < MAX_MAPSOUNDS ? m_aKeys[Index] : 0; }
	// TexStudio: identity key of a map sound item (0 = cannot tell, never reused)
	static uint64_t ComputeKey(IMap *pMap, const CMapItemSound *pSound);
	int Sample(int Index) const { return Index >= 0 && Index < MAX_MAPSOUNDS ? m_aSounds[Index] : -1; }
	void OnRender() override;
	void OnStateChange(int NewState, int OldState) override;
};

#endif // GAME_CLIENT_COMPONENTS_MAPSOUNDS_H
