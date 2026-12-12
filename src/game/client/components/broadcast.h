/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_BROADCAST_H
#define GAME_CLIENT_COMPONENTS_BROADCAST_H

#include <engine/textrender.h>

#include <game/client/component.h>

#include <cstdint>

class CBroadcast : public CComponent
{
	// broadcasts
	char m_aBroadcastText[1024];
	int m_BroadcastTick;
	float m_BroadcastRenderOffset;
	STextContainerIndex m_TextContainerIndex;

	// TexStudio: "Map reloading..." notification on its own line under the
	// server broadcast. It fades/slides in when a reload starts (staged swap
	// preparation or a normal map change while online), stays while the
	// reload runs and fades/slides out after it completes. The animation is
	// driven by rendered frames, not wall-clock time since the trigger, so a
	// synchronous load that blocks the main thread cannot make it pop in at
	// full alpha afterwards; a minimum on-screen time likewise keeps a very
	// fast staged swap from flashing it for a single frame. This state
	// deliberately survives OnReset(), which runs in the middle of every
	// normal reload.
	bool m_MapReloadActive = false; // a reload is currently running
	bool m_MapReloadHideRequested = false; // reload finished, fade out once shown long enough
	float m_MapReloadAlpha = 0.0f;
	float m_MapReloadVisibleTime = 0.0f; // seconds actually rendered (min. hold + safety cap)
	float m_MapReloadY = -1.0f; // smoothed line position, -1 = snap to target
	int64_t m_MapReloadLastRenderTime = 0;
	STextContainerIndex m_MapReloadTextContainerIndex;

	// Returns the Y below the rendered server broadcast (its own Y if none).
	float RenderServerBroadcast();
	void RenderMapReloadNotification(float ServerBroadcastBottomY, float DeltaTime);

public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnWindowResize() override;
	void OnRender() override;
	void OnStateChange(int NewState, int OldState) override;
	void OnMessage(int MsgType, void *pRawMsg) override;

	void DoBroadcast(const char *pText);

	// TexStudio: map-reloading notification (see above). Show is idempotent
	// (a superseding reload keeps the current alpha), Hide only starts the
	// fade-out; both are no-ops when nothing is showing.
	void ShowMapReloadNotification();
	void HideMapReloadNotification();
};

#endif
