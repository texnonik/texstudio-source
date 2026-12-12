#include "sound.h"

#include <base/mem.h> // TexStudio: deferred save capture

#include <engine/sound.h>

CEditorSound::CEditorSound(CEditorMap *pMap) :
	CMapObject(pMap)
{
}

CEditorSound::~CEditorSound()
{
	Sound()->UnloadSample(m_SoundId);
	if(!mem_capture_release(m_pData, false)) // TexStudio: a background save may still be reading it
		free(m_pData);
	m_pData = nullptr;
}
