/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "broadcast.h"

#include <base/color.h>
#include <base/log.h>
#include <base/log_color.h>
#include <base/time.h>

#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <generated/protocol.h>

#include <game/client/components/important_alert.h>
#include <game/client/components/motd.h>
#include <game/client/components/scoreboard.h>
#include <game/client/gameclient.h>
#include <game/localization.h>

#include <algorithm>

namespace
{
// TexStudio: map-reloading notification animation (seconds / screen units
// of the 300-high broadcast screen). Frame-driven, see broadcast.h.
constexpr float MAP_RELOAD_FADE_IN_TIME = 0.35f;
constexpr float MAP_RELOAD_FADE_OUT_TIME = 0.45f;
constexpr float MAP_RELOAD_MIN_VISIBLE_TIME = 1.0f;
constexpr float MAP_RELOAD_MAX_VISIBLE_TIME = 30.0f; // safety: never stick forever
constexpr float MAP_RELOAD_FONT_SIZE = 11.0f;
constexpr float MAP_RELOAD_Y = 40.0f; // same line as the server broadcast
constexpr float MAP_RELOAD_SLIDE_DISTANCE = 8.0f;
} // namespace

void CBroadcast::OnReset()
{
	m_BroadcastTick = 0;
	m_BroadcastRenderOffset = -1.0f;
	TextRender()->DeleteTextContainer(m_TextContainerIndex);
	// TexStudio: only the text container is dropped (recreated on the next
	// render); the reload notification state itself must survive the reset
	// that runs in the middle of a normal reload.
	TextRender()->DeleteTextContainer(m_MapReloadTextContainerIndex);
	m_MapReloadLastRenderTime = 0;
}

void CBroadcast::OnWindowResize()
{
	m_BroadcastRenderOffset = -1.0f;
	TextRender()->DeleteTextContainer(m_TextContainerIndex);
	TextRender()->DeleteTextContainer(m_MapReloadTextContainerIndex);
	m_MapReloadY = -1.0f;
	m_MapReloadLastRenderTime = 0;
}

void CBroadcast::OnStateChange(int NewState, int OldState)
{
	// TexStudio: a normal map reload is the online -> loading -> online
	// round trip (first connect is connecting -> loading, so it stays
	// silent). The staged in-place swap never leaves the online state and
	// drives Show/Hide from staged_map_client.cpp instead.
	if(NewState == IClient::STATE_LOADING && OldState == IClient::STATE_ONLINE)
		ShowMapReloadNotification();
	else if(NewState == IClient::STATE_ONLINE && OldState == IClient::STATE_LOADING)
		HideMapReloadNotification();
	else if(NewState == IClient::STATE_OFFLINE)
	{
		m_MapReloadActive = false;
		m_MapReloadHideRequested = false;
		m_MapReloadAlpha = 0.0f;
		m_MapReloadVisibleTime = 0.0f;
		m_MapReloadY = -1.0f;
	}
	if(NewState == IClient::STATE_LOADING)
		m_MapReloadLastRenderTime = 0; // freeze the animation while loading
}

void CBroadcast::ShowMapReloadNotification()
{
	// Fresh or superseding reload: restart the min. hold / safety cap, but
	// keep the current alpha so a supersede does not pop.
	m_MapReloadVisibleTime = 0.0f;
	m_MapReloadActive = true;
	m_MapReloadHideRequested = false;
}

void CBroadcast::HideMapReloadNotification()
{
	if(!m_MapReloadActive && m_MapReloadAlpha <= 0.0f)
		return; // nothing showing (e.g. abort arriving after a disconnect)
	m_MapReloadActive = false;
	m_MapReloadHideRequested = true;
}

void CBroadcast::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		m_MapReloadLastRenderTime = 0;
		return;
	}

	const int64_t Now = time_get();
	float DeltaTime = 0.0f;
	if(m_MapReloadLastRenderTime != 0)
		DeltaTime = std::clamp((float)((Now - m_MapReloadLastRenderTime) / (double)time_freq()), 0.0f, 0.1f);
	m_MapReloadLastRenderTime = Now;

	if(GameClient()->m_Scoreboard.IsActive() ||
		GameClient()->m_Motd.IsActive() ||
		GameClient()->m_ImportantAlert.IsActive())
	{
		// Hidden under these like the server broadcast. The animation
		// freezes meanwhile (the render time above still advances, so the
		// next step does not jump) and resumes when they close.
		return;
	}

	const float ServerBroadcastBottomY = RenderServerBroadcast();
	RenderMapReloadNotification(ServerBroadcastBottomY, DeltaTime);
}

void CBroadcast::RenderMapReloadNotification(float ServerBroadcastBottomY, float DeltaTime)
{
	const bool Enabled = g_Config.m_ClShowMapReloadNotification != 0;
	if(Enabled && (m_MapReloadActive || m_MapReloadAlpha > 0.0f))
		m_MapReloadVisibleTime += DeltaTime;
	if(m_MapReloadActive && m_MapReloadVisibleTime >= MAP_RELOAD_MAX_VISIBLE_TIME)
		HideMapReloadNotification(); // reload never reported completion

	const bool WantVisible = Enabled &&
		(m_MapReloadActive || (m_MapReloadHideRequested && m_MapReloadVisibleTime < MAP_RELOAD_MIN_VISIBLE_TIME));
	if(WantVisible)
		m_MapReloadAlpha = std::min(1.0f, m_MapReloadAlpha + DeltaTime / MAP_RELOAD_FADE_IN_TIME);
	else
		m_MapReloadAlpha = std::max(0.0f, m_MapReloadAlpha - DeltaTime / MAP_RELOAD_FADE_OUT_TIME);
	if(m_MapReloadAlpha <= 0.0f && !m_MapReloadActive && !WantVisible)
	{
		m_MapReloadHideRequested = false;
		m_MapReloadVisibleTime = 0.0f;
		m_MapReloadY = -1.0f;
		return;
	}
	if(!Enabled || m_MapReloadAlpha <= 0.0f)
		return; // toggled off (fading out unseen), or first frame of the fade-in

	const float Height = 300.0f;
	const float Width = Height * Graphics()->ScreenAspect();
	Graphics()->MapScreenToSize(Width, Height);

	if(!m_MapReloadTextContainerIndex.Valid())
	{
		CTextCursor Cursor;
		Cursor.SetPosition(vec2(0.0f, 0.0f));
		Cursor.m_FontSize = MAP_RELOAD_FONT_SIZE;
		Cursor.m_LineWidth = Width;
		TextRender()->CreateTextContainer(m_MapReloadTextContainerIndex, &Cursor, Localize("Map reloading..."));
	}
	if(!m_MapReloadTextContainerIndex.Valid())
		return;

	// Own line under the server broadcast; glide to it when a broadcast
	// appears or expires instead of jumping, and slide down into place
	// while fading in (and back up while fading out).
	const float TargetY = ServerBroadcastBottomY > MAP_RELOAD_Y ? ServerBroadcastBottomY + 3.0f : MAP_RELOAD_Y;
	if(m_MapReloadY < 0.0f)
		m_MapReloadY = TargetY;
	else
		m_MapReloadY += (TargetY - m_MapReloadY) * std::min(1.0f, DeltaTime * 10.0f);
	const float Eased = m_MapReloadAlpha * m_MapReloadAlpha * (3.0f - 2.0f * m_MapReloadAlpha);
	const float TextWidth = TextRender()->GetBoundingBoxTextContainer(m_MapReloadTextContainerIndex).m_W;
	const float X = Width / 2.0f - TextWidth / 2.0f;
	const float Y = m_MapReloadY - (1.0f - Eased) * MAP_RELOAD_SLIDE_DISTANCE;

	ColorRGBA TextColor = TextRender()->DefaultTextColor();
	TextColor.a *= Eased;
	ColorRGBA OutlineColor = TextRender()->DefaultTextOutlineColor();
	OutlineColor.a *= Eased;
	TextRender()->RenderTextContainer(m_MapReloadTextContainerIndex, TextColor, OutlineColor, X, Y);
}

float CBroadcast::RenderServerBroadcast()
{
	if(!g_Config.m_ClShowBroadcasts)
		return MAP_RELOAD_Y;

	const float SecondsRemaining = (m_BroadcastTick - Client()->GameTick(g_Config.m_ClDummy)) / (float)Client()->GameTickSpeed();
	if(SecondsRemaining <= 0.0f)
	{
		TextRender()->DeleteTextContainer(m_TextContainerIndex);
		return MAP_RELOAD_Y;
	}

	const float Height = 300.0f;
	const float Width = Height * Graphics()->ScreenAspect();
	Graphics()->MapScreenToSize(Width, Height);

	if(m_BroadcastRenderOffset < 0.0f)
		m_BroadcastRenderOffset = Width / 2.0f - TextRender()->TextWidth(12.0f, m_aBroadcastText, -1, Width) / 2.0f;

	if(!m_TextContainerIndex.Valid())
	{
		CTextCursor Cursor;
		Cursor.SetPosition(vec2(m_BroadcastRenderOffset, 40.0f));
		Cursor.m_FontSize = 12.0f;
		Cursor.m_LineWidth = Width;
		TextRender()->CreateTextContainer(m_TextContainerIndex, &Cursor, m_aBroadcastText);
	}
	if(m_TextContainerIndex.Valid())
	{
		const float Alpha = SecondsRemaining >= 1.0f ? 1.0f : SecondsRemaining;
		ColorRGBA TextColor = TextRender()->DefaultTextColor();
		TextColor.a *= Alpha;
		ColorRGBA OutlineColor = TextRender()->DefaultTextOutlineColor();
		OutlineColor.a *= Alpha;
		TextRender()->RenderTextContainer(m_TextContainerIndex, TextColor, OutlineColor);
		// TexStudio: the reload notification goes on the line below this,
		// however many lines the server broadcast wraps to.
		return MAP_RELOAD_Y + TextRender()->GetBoundingBoxTextContainer(m_TextContainerIndex).m_H;
	}
	return MAP_RELOAD_Y;
}

void CBroadcast::OnMessage(int MsgType, void *pRawMsg)
{
	if(MsgType == NETMSGTYPE_SV_BROADCAST)
	{
		const CNetMsg_Sv_Broadcast *pMsg = (CNetMsg_Sv_Broadcast *)pRawMsg;
		DoBroadcast(pMsg->m_pMessage);
	}
}

void CBroadcast::DoBroadcast(const char *pText)
{
	str_copy(m_aBroadcastText, pText);
	m_BroadcastTick = Client()->GameTick(g_Config.m_ClDummy) + Client()->GameTickSpeed() * 10;
	m_BroadcastRenderOffset = -1.0f;
	TextRender()->DeleteTextContainer(m_TextContainerIndex);

	if(g_Config.m_ClPrintBroadcasts)
	{
		const LOG_COLOR LogColor = color_cast<LOG_COLOR>(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor)));
		char aLine[sizeof(m_aBroadcastText)];
		while((pText = str_next_token(pText, "\n", aLine, sizeof(aLine))))
		{
			if(aLine[0] != '\0')
			{
				log_info_color(LogColor, "broadcast", "%s", aLine);
			}
		}
	}
}
