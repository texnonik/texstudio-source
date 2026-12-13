/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "players.h"

#include <game/client/prediction/entities/character.h>

#include <base/color.h>
#include <base/dbg.h>
#include <base/math.h>

#include <engine/client/enums.h>
#include <engine/demo.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <generated/client_data.h>
#include <generated/client_data7.h>
#include <generated/protocol.h>

#include <game/client/animstate.h>
#include <game/client/components/controls.h>
#include <game/client/components/effects.h>
#include <game/client/components/flow.h>
#include <game/client/components/skins.h>
#include <game/client/components/sounds.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <iterator>
#include <vector>

static float CalculateHandAngle(vec2 Dir, float AngleOffset)
{
	const float Angle = angle(Dir);
	if(Dir.x < 0.0f)
	{
		return Angle - AngleOffset;
	}
	else
	{
		return Angle + AngleOffset;
	}
}

static vec2 CalculateHandPosition(vec2 CenterPos, vec2 Dir, vec2 PostRotOffset)
{
	vec2 DirY = vec2(-Dir.y, Dir.x);
	if(Dir.x < 0.0f)
	{
		DirY = -DirY;
	}
	return CenterPos + Dir + Dir * PostRotOffset.x + DirY * PostRotOffset.y;
}

void CPlayers::RenderHand(const CTeeRenderInfo *pInfo, vec2 CenterPos, vec2 Dir, float AngleOffset, vec2 PostRotOffset, float Alpha)
{
	const vec2 HandPos = CalculateHandPosition(CenterPos, Dir, PostRotOffset);
	const float HandAngle = CalculateHandAngle(Dir, AngleOffset);
	if(pInfo->m_aSixup[g_Config.m_ClDummy].PartTexture(protocol7::SKINPART_HANDS).IsValid())
	{
		RenderHand7(pInfo, HandPos, HandAngle, Alpha);
	}
	else
	{
		RenderHand6(pInfo, HandPos, HandAngle, Alpha);
	}
}

void CPlayers::RenderHand7(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha)
{
	// in-game hand size is 15 when tee size is 64
	const float BaseSize = 15.0f * (pInfo->m_Size / 64.0f);
	IGraphics::CQuadItem QuadOutline(HandPos.x, HandPos.y, 2 * BaseSize, 2 * BaseSize);
	IGraphics::CQuadItem QuadHand = QuadOutline;

	Graphics()->TextureSet(pInfo->m_aSixup[g_Config.m_ClDummy].PartTexture(protocol7::SKINPART_HANDS));
	Graphics()->QuadsBegin();
	Graphics()->SetColor(pInfo->m_aSixup[g_Config.m_ClDummy].m_aColors[protocol7::SKINPART_HANDS].WithAlpha(Alpha));
	Graphics()->QuadsSetRotation(HandAngle);
	Graphics()->SelectSprite7(client_data7::SPRITE_TEE_HAND_OUTLINE);
	Graphics()->QuadsDraw(&QuadOutline, 1);
	Graphics()->SelectSprite7(client_data7::SPRITE_TEE_HAND);
	Graphics()->QuadsDraw(&QuadHand, 1);
	Graphics()->QuadsEnd();
}

void CPlayers::RenderHand6(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha)
{
	const CSkin::CSkinTextures *pSkinTextures = pInfo->m_CustomColoredSkin ? &pInfo->m_ColorableRenderSkin : &pInfo->m_OriginalRenderSkin;

	Graphics()->SetColor(pInfo->m_ColorBody.WithAlpha(Alpha));
	Graphics()->QuadsSetRotation(HandAngle);
	Graphics()->TextureSet(pSkinTextures->m_HandsOutline);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, NUM_WEAPONS * 2, HandPos.x, HandPos.y);
	Graphics()->TextureSet(pSkinTextures->m_Hands);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, NUM_WEAPONS * 2 + 1, HandPos.x, HandPos.y);
}

float CPlayers::GetPlayerTargetAngle(
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	int ClientId,
	float Intra)
{
	if(GameClient()->PredictDummy() && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)
	{
		const CNetObj_PlayerInput &Input = g_Config.m_ClDummyHammer ? GameClient()->m_HammerInput : GameClient()->m_DummyInput;
		return angle(vec2(Input.m_TargetX, Input.m_TargetY));
	}

	// with dummy copy, use the same angle as local player
	if((GameClient()->m_Snap.m_LocalClientId == ClientId || (GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)) &&
		!GameClient()->m_Snap.m_SpecInfo.m_Active && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		// calculate what would be sent to the server from our current input
		vec2 Direction = normalize(vec2((int)GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy].x, (int)GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy].y));

		// fix direction if mouse is exactly in the center
		if(Direction == vec2(0.0f, 0.0f))
			Direction = vec2(1.0f, 0.0f);

		return angle(Direction);
	}

	// using unpredicted angle when rendering other players in-game
	if(ClientId >= 0)
		Intra = Client()->IntraGameTick(g_Config.m_ClDummy);

	if(ClientId >= 0 && GameClient()->m_Snap.m_aCharacters[ClientId].m_HasExtendedDisplayInfo)
	{
		const CNetObj_DDNetCharacter *pExtendedData = &GameClient()->m_Snap.m_aCharacters[ClientId].m_ExtendedData;
		const CNetObj_DDNetCharacter *pPrevExtendedData = GameClient()->m_Snap.m_aCharacters[ClientId].m_pPrevExtendedData;
		if(pPrevExtendedData)
		{
			float MixX = mix((float)pPrevExtendedData->m_TargetX, (float)pExtendedData->m_TargetX, Intra);
			float MixY = mix((float)pPrevExtendedData->m_TargetY, (float)pExtendedData->m_TargetY, Intra);
			return angle(vec2(MixX, MixY));
		}
		else
		{
			return angle(vec2(pExtendedData->m_TargetX, pExtendedData->m_TargetY));
		}
	}
	else
	{
		// If the player moves their weapon through top, then change
		// the end angle by 2*Pi, so that the mix function will use the
		// short path and not the long one.
		if(pPlayerChar->m_Angle > (256.0f * pi) && pPrevChar->m_Angle < 0)
		{
			return mix((float)pPrevChar->m_Angle, (float)(pPlayerChar->m_Angle - 256.0f * 2 * pi), Intra) / 256.0f;
		}
		else if(pPlayerChar->m_Angle < 0 && pPrevChar->m_Angle > (256.0f * pi))
		{
			return mix((float)pPrevChar->m_Angle, (float)(pPlayerChar->m_Angle + 256.0f * 2 * pi), Intra) / 256.0f;
		}
		else
		{
			return mix((float)pPrevChar->m_Angle, (float)pPlayerChar->m_Angle, Intra) / 256.0f;
		}
	}
}

void CPlayers::RenderHookCollLine(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	int ClientId)
{
	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	dbg_assert(in_range(ClientId, MAX_CLIENTS - 1), "invalid client id (%d)", ClientId);

	if(!GameClient()->m_GameInfo.m_AllowHookColl)
		return;

	bool Local = GameClient()->m_Snap.m_LocalClientId == ClientId;

#if defined(CONF_VIDEORECORDER)
	if(IVideo::Current() && !g_Config.m_ClVideoShowHookCollOther && !Local)
		return;
#endif

	bool Aim = (Player.m_PlayerFlags & PLAYERFLAG_AIM);
	if(!Client()->ServerCapAnyPlayerFlag())
	{
		for(int i = 0; i < NUM_DUMMIES; i++)
		{
			if(ClientId == GameClient()->m_aLocalIds[i])
			{
				Aim = GameClient()->m_Controls.m_aShowHookColl[i];
				break;
			}
		}
	}

	if(GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)
		Aim = false; // don't use unpredicted with copy moves

	bool AlwaysRenderHookColl = (Local ? g_Config.m_ClShowHookCollOwn : g_Config.m_ClShowHookCollOther) == 2;
	bool RenderHookCollPlayer = Aim && (Local ? g_Config.m_ClShowHookCollOwn : g_Config.m_ClShowHookCollOther) > 0;
	if(Local && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		RenderHookCollPlayer = GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy] && g_Config.m_ClShowHookCollOwn > 0;

	if(GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves &&
		GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId && GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy] &&
		Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		RenderHookCollPlayer = g_Config.m_ClShowHookCollOther > 0;
	}

	if(!AlwaysRenderHookColl && !RenderHookCollPlayer)
		return;

	float Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);
	float Angle = GetPlayerTargetAngle(&Prev, &Player, ClientId, Intra);

	vec2 Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	vec2 Direction = direction(Angle);

	// When the other player isn't predicted, we don't know their tunes.
	// Use our own tunes instead. This is wrong, but a good heuristic.
	const CCharacterCore &PlayerCore = GameClient()->m_aClients[ClientId].m_IsPredicted ? GameClient()->m_aClients[ClientId].m_Predicted : GameClient()->m_aClients[GameClient()->m_aLocalIds[g_Config.m_ClDummy]].m_Predicted;
	float HookLength = PlayerCore.m_Tuning.m_HookLength;
	float HookFireSpeed = PlayerCore.m_Tuning.m_HookFireSpeed;

	// show where a grenade would fly, same steps as the projectile
	const int ActiveWeapon = GameClient()->m_aClients[ClientId].m_IsPredicted ? GameClient()->m_aClients[ClientId].m_Predicted.m_ActiveWeapon : Player.m_Weapon;
	const float GrenadeAlpha = g_Config.m_ClHookCollAlpha / 100.0f;
	if(g_Config.m_ClShowGrenadePath && Local && RenderHookCollPlayer && GameClient()->PracticeToolsAllowed() && ActiveWeapon == WEAPON_GRENADE && GrenadeAlpha > 0.0f)
	{
		const float GrenadeCurvature = PlayerCore.m_Tuning.m_GrenadeCurvature;
		const float GrenadeSpeed = PlayerCore.m_Tuning.m_GrenadeSpeed;
		const int TickSpeed = Client()->GameTickSpeed();
		const int GrenadeTicks = std::min((int)(PlayerCore.m_Tuning.m_GrenadeLifetime * TickSpeed), 10 * TickSpeed);
		const vec2 GrenadeStart = Position + Direction * CCharacterCore::PhysicalSize() * 0.75f;
		const float GrenadeWidth = (0.5f + std::max(g_Config.m_ClHookCollSize - 1, 0) * 0.25f) * GameClient()->m_Camera.m_Zoom;

		std::vector<IGraphics::CFreeformItem> vGrenadeQuads;
		vec2 GrenadeEnd = GrenadeStart;
		for(int Tick = 1; Tick <= GrenadeTicks; Tick++)
		{
			const vec2 From = CalcPos(GrenadeStart, Direction, GrenadeCurvature, GrenadeSpeed, (Tick - 1) / (float)TickSpeed);
			const vec2 To = CalcPos(GrenadeStart, Direction, GrenadeCurvature, GrenadeSpeed, Tick / (float)TickSpeed);
			const bool Hit = Collision()->IntersectLine(From, To, &GrenadeEnd, nullptr) != 0;
			if(distance(From, GrenadeEnd) > 0.0f)
			{
				const vec2 Dir = normalize(GrenadeEnd - From);
				const vec2 Perp = vec2(Dir.y, -Dir.x) * GrenadeWidth;
				const vec2 Pos0 = GrenadeEnd - Perp, Pos1 = GrenadeEnd + Perp, Pos2 = From - Perp, Pos3 = From + Perp;
				vGrenadeQuads.emplace_back(Pos0.x, Pos0.y, Pos1.x, Pos1.y, Pos2.x, Pos2.y, Pos3.x, Pos3.y);
			}
			if(Hit)
				break;
		}

		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		Graphics()->SetColor(1.0f, 0.6f, 0.2f, GrenadeAlpha);
		if(!vGrenadeQuads.empty())
			Graphics()->QuadsDrawFreeform(vGrenadeQuads.data(), vGrenadeQuads.size());
		Graphics()->DrawCircle(GrenadeEnd.x, GrenadeEnd.y, 8.0f, 16);
		Graphics()->QuadsEnd();
	}

	// Check, if the player is outside the screen-rect
	// If the map contains hook teleports, we are out of luck since we don't know if it will enter the screen at any point.
	if(!Collision()->HasHookTeleIns())
	{
		const float MaxHookReach = HookLength + HookFireSpeed;

		if(Position.x < ScreenRect.m_TopLeft.x - (Direction.x >= 0 ? MaxHookReach : 0) ||
			Position.x > ScreenRect.m_BottomRight.x + (Direction.x <= 0 ? MaxHookReach : 0) ||
			Position.y < ScreenRect.m_TopLeft.y - (Direction.y >= 0 ? MaxHookReach : 0) ||
			Position.y > ScreenRect.m_BottomRight.y + (Direction.y <= 0 ? MaxHookReach : 0))
		{
			return;
		}
	}

	static constexpr float HOOK_START_DISTANCE = CCharacterCore::PhysicalSize() * 1.5f;

	// janky physics
	if(HookLength < HOOK_START_DISTANCE || HookFireSpeed <= 0.0f)
		return;

	vec2 QuantizedDirection = Direction;
	vec2 StartOffset = Direction * HOOK_START_DISTANCE;
	vec2 BasePos = Position;
	vec2 LineStartPos = BasePos + StartOffset;
	vec2 SegmentStartPos = LineStartPos;

	ColorRGBA HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorNoColl));
	std::vector<IGraphics::CLineItem> vLineSegments;

	const int MaxHookTicks = 5 * Client()->GameTickSpeed(); // calculating above 5 seconds is very expensive and unlikely to happen

	auto AddHookPlayerSegment = [&](const vec2 &StartPos, const vec2 &EndPos, const vec2 &HookablePlayerPosition, const vec2 &HitPos) {
		HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl));

		// stop hookline at player circle so it looks better
		vec2 aIntersections[2];
		int NumIntersections = intersect_line_circle(StartPos, EndPos, HookablePlayerPosition, CCharacterCore::PhysicalSize() * 1.45f / 2.0f, aIntersections);
		if(NumIntersections == 2)
		{
			if(distance(Position, aIntersections[0]) < distance(Position, aIntersections[1]))
				vLineSegments.emplace_back(StartPos, aIntersections[0]);
			else
				vLineSegments.emplace_back(StartPos, aIntersections[1]);
		}
		else if(NumIntersections == 1)
		{
			vLineSegments.emplace_back(StartPos, aIntersections[0]);
		}
		else
		{
			vLineSegments.emplace_back(StartPos, HitPos);
		}
	};

	// simulate the hook into the future
	int HookTick;
	bool HookEnteredTelehook = false;
	std::optional<IGraphics::CLineItem> HookTipLineSegment;
	for(HookTick = 0; HookTick < MaxHookTicks; ++HookTick)
	{
		int Tele;
		vec2 HitPos, IntersectedPlayerPosition;
		vec2 SegmentEndPos = SegmentStartPos + QuantizedDirection * HookFireSpeed;

		// check if a hook would enter retracting state in this tick
		if(distance(BasePos, SegmentEndPos) > HookLength)
		{
			// check if the retracting hook hits a player
			if(!HookEnteredTelehook)
			{
				vec2 RetractingHookEndPos = BasePos + normalize(SegmentEndPos - BasePos) * HookLength;
				// you can't hook a player, if the hook is behind solids, however you miss the solids as well
				int Hit = Collision()->IntersectLineTeleHook(SegmentStartPos, RetractingHookEndPos, &HitPos, nullptr, &Tele);

				if(GameClient()->IntersectCharacter(SegmentStartPos, HitPos, RetractingHookEndPos, ClientId, &IntersectedPlayerPosition) != -1)
				{
					AddHookPlayerSegment(LineStartPos, SegmentEndPos, IntersectedPlayerPosition, RetractingHookEndPos);
					break;
				}

				// Retracting hooks don't go through hook teleporters
				if(Hit && Hit != TILE_TELEINHOOK)
				{
					// The hook misses the player, but also misses the solid
					vLineSegments.emplace_back(LineStartPos, SegmentStartPos);

					// The player hook misses due to a solid
					HookTipLineSegment = IGraphics::CLineItem(SegmentStartPos, HitPos);
					break;
				}

				// we are missing the player, the solid hookline stopped already, but we want this extra line segment
				// the player-hooking-hook is only longer, if we didn't go through a tele hook
				HookTipLineSegment = IGraphics::CLineItem(SegmentStartPos, RetractingHookEndPos);
			}

			// the line is too long here, and the hook retracts, use old position
			vLineSegments.emplace_back(LineStartPos, SegmentStartPos);
			break;
		}

		// check for map collisions
		int Hit = Collision()->IntersectLineTeleHook(SegmentStartPos, SegmentEndPos, &HitPos, nullptr, &Tele);

		// check if we intersect a player
		if(GameClient()->IntersectCharacter(SegmentStartPos, HitPos, SegmentEndPos, ClientId, &IntersectedPlayerPosition) != -1)
		{
			AddHookPlayerSegment(LineStartPos, HitPos, IntersectedPlayerPosition, SegmentEndPos);
			break;
		}

		// we hit nothing, continue calculating segments
		if(!Hit)
		{
			SegmentStartPos = SegmentEndPos;
			SegmentStartPos.x = round_to_int(SegmentStartPos.x);
			SegmentStartPos.y = round_to_int(SegmentStartPos.y);

			// direction is always the same after the first tick quantization
			if(HookTick == 0)
			{
				QuantizedDirection.x = round_to_int(QuantizedDirection.x * 256.0f) / 256.0f;
				QuantizedDirection.y = round_to_int(QuantizedDirection.y * 256.0f) / 256.0f;
			}
			continue;
		}

		// we hit a solid / hook stopper
		if(Hit != TILE_TELEINHOOK)
		{
			if(Hit != TILE_NOHOOK)
				HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorHookableColl));
			vLineSegments.emplace_back(LineStartPos, HitPos);
			break;
		}

		// we are hitting TILE_TELEINHOOK
		vLineSegments.emplace_back(LineStartPos, HitPos);
		HookEnteredTelehook = true;

		// check tele outs
		const std::vector<vec2> &vTeleOuts = Collision()->TeleOuts(Tele - 1);
		if(vTeleOuts.empty())
		{
			// the hook gets stuck, this is a feature or a bug
			HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorHookableColl));
			break;
		}
		else if(vTeleOuts.size() > 1)
		{
			// we don't know which teleout the hook takes, just invert the color
			HookCollColor = color_invert(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl)));
			break;
		}

		// go through one teleout, update positions and continue
		BasePos = vTeleOuts[0];
		LineStartPos = BasePos; // make the line start in the teleporter to prevent a gap
		SegmentStartPos = BasePos + Direction * HOOK_START_DISTANCE;
		SegmentStartPos.x = round_to_int(SegmentStartPos.x);
		SegmentStartPos.y = round_to_int(SegmentStartPos.y);

		// direction is always the same after the first tick quantization
		if(HookTick == 0)
		{
			QuantizedDirection.x = round_to_int(QuantizedDirection.x * 256.0f) / 256.0f;
			QuantizedDirection.y = round_to_int(QuantizedDirection.y * 256.0f) / 256.0f;
		}
	}

	// The hook line is too expensive to calculate and didn't hit anything before, just set a straight line
	if(HookTick >= MaxHookTicks && vLineSegments.empty())
	{
		// we simply don't know if we hit anything or not
		HookCollColor = color_invert(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl)));
		vLineSegments.emplace_back(LineStartPos, BasePos + QuantizedDirection * HookLength);
	}

	// add a line from the player to the start position to prevent a visual gap
	vLineSegments.emplace_back(Position, Position + StartOffset);

	if(AlwaysRenderHookColl && RenderHookCollPlayer)
	{
		// invert the hook coll colors when using cl_show_hook_coll_always and +showhookcoll is pressed
		HookCollColor = color_invert(HookCollColor);
	}

	// Render hook coll line
	const int HookCollSize = Local ? g_Config.m_ClHookCollSize : g_Config.m_ClHookCollSizeOther;

	float Alpha = GameClient()->IsOtherTeam(ClientId) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	Alpha *= (float)g_Config.m_ClHookCollAlpha / 100;
	if(Alpha <= 0.0f)
		return;
	ColorRGBA HookCollTipColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollTipColor, true));

	Graphics()->TextureClear();
	if(HookCollSize > 0)
	{
		std::vector<IGraphics::CFreeformItem> vLineQuadSegments;
		vLineQuadSegments.reserve(vLineSegments.size());

		float LineWidth = 0.5f + (float)(HookCollSize - 1) * 0.25f;
		const vec2 PerpToAngle = normalize(vec2(Direction.y, -Direction.x)) * GameClient()->m_Camera.m_Zoom;

		auto ConvertLineSegments = [&](const IGraphics::CLineItem &LineSegment) {
			vec2 DrawInitPos(LineSegment.m_X0, LineSegment.m_Y0);
			vec2 DrawFinishPos(LineSegment.m_X1, LineSegment.m_Y1);
			vec2 Pos0 = DrawFinishPos + PerpToAngle * -LineWidth;
			vec2 Pos1 = DrawFinishPos + PerpToAngle * LineWidth;
			vec2 Pos2 = DrawInitPos + PerpToAngle * -LineWidth;
			vec2 Pos3 = DrawInitPos + PerpToAngle * LineWidth;
			vLineQuadSegments.emplace_back(Pos0.x, Pos0.y, Pos1.x, Pos1.y, Pos2.x, Pos2.y, Pos3.x, Pos3.y);
		};

		for(const auto &LineSegment : vLineSegments)
		{
			ConvertLineSegments(LineSegment);
		}

		vLineSegments.clear();

		Graphics()->QuadsBegin();
		Graphics()->SetColor(HookCollColor.WithAlpha(Alpha));
		Graphics()->QuadsDrawFreeform(vLineQuadSegments.data(), vLineQuadSegments.size());
		if(HookTipLineSegment.has_value() && HookCollTipColor.a > 0.0f)
		{
			vLineQuadSegments.clear();
			ConvertLineSegments(HookTipLineSegment.value());
			Graphics()->SetColor(HookCollTipColor.WithMultipliedAlpha(Alpha));
			Graphics()->QuadsDrawFreeform(vLineQuadSegments.data(), vLineQuadSegments.size());
		}
		Graphics()->QuadsEnd();
	}
	else
	{
		Graphics()->LinesBegin();
		Graphics()->SetColor(HookCollColor.WithAlpha(Alpha));
		Graphics()->LinesDraw(vLineSegments.data(), vLineSegments.size());
		if(HookTipLineSegment.has_value() && HookCollTipColor.a > 0.0f)
		{
			Graphics()->SetColor(HookCollTipColor.WithMultipliedAlpha(Alpha));
			Graphics()->LinesDraw(&HookTipLineSegment.value(), 1);
		}
		Graphics()->LinesEnd();
	}
}

void CPlayers::RenderHook(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	const CTeeRenderInfo *pRenderInfo,
	int ClientId,
	float Intra)
{
	if(pPlayerChar->m_HookState <= 0)
		return;

	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	CTeeRenderInfo RenderInfo = *pRenderInfo;

	// don't render hooks to not active character cores
	if(pPlayerChar->m_HookedPlayer != -1 && !GameClient()->m_Snap.m_aCharacters[pPlayerChar->m_HookedPlayer].m_Active)
		return;

	if(ClientId >= 0)
		Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);

	bool OtherTeam = GameClient()->IsOtherTeam(ClientId);
	float Alpha = (OtherTeam || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	if(ClientId == -2) // ghost
		Alpha = g_Config.m_ClRaceGhostAlpha / 100.0f;
	if(ClientId == -3) // TexStudio: a player of another server (watch servers) drawn like a real one
		Alpha = 1.0f;

	RenderInfo.m_Size = 64.0f;

	vec2 Position;
	if(in_range(ClientId, MAX_CLIENTS - 1))
		Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	else
		Position = mix(vec2(Prev.m_X, Prev.m_Y), vec2(Player.m_X, Player.m_Y), Intra);

	// draw hook
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	if(ClientId < 0 && ClientId != -3)
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.5f);

	vec2 Pos = Position;
	vec2 HookPos;

	if(in_range(pPlayerChar->m_HookedPlayer, MAX_CLIENTS - 1))
		HookPos = GameClient()->m_aClients[pPlayerChar->m_HookedPlayer].m_RenderPos;
	else
		HookPos = mix(vec2(Prev.m_HookX, Prev.m_HookY), vec2(Player.m_HookX, Player.m_HookY), Intra);

	if((Pos.x < ScreenRect.m_TopLeft.x && HookPos.x < ScreenRect.m_TopLeft.x) ||
		(Pos.x > ScreenRect.m_BottomRight.x && HookPos.x > ScreenRect.m_BottomRight.x) ||
		(Pos.y < ScreenRect.m_TopLeft.y && HookPos.y < ScreenRect.m_TopLeft.y) ||
		(Pos.y > ScreenRect.m_BottomRight.y && HookPos.y > ScreenRect.m_BottomRight.y))
		return;

	float d = distance(Pos, HookPos);
	vec2 Dir = normalize(Pos - HookPos);

	Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookHead);
	Graphics()->QuadsSetRotation(angle(Dir) + pi);
	// render head
	int QuadOffset = NUM_WEAPONS * 2 + 2;
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, HookPos.x, HookPos.y);

	// render chain
	++QuadOffset;
	static IGraphics::SRenderSpriteInfo s_aHookChainRenderInfo[1024];
	int HookChainCount = 0;
	for(float f = 24; f < d && HookChainCount < 1024; f += 24, ++HookChainCount)
	{
		vec2 p = HookPos + Dir * f;
		s_aHookChainRenderInfo[HookChainCount].m_Pos[0] = p.x;
		s_aHookChainRenderInfo[HookChainCount].m_Pos[1] = p.y;
		s_aHookChainRenderInfo[HookChainCount].m_Scale = 1;
		s_aHookChainRenderInfo[HookChainCount].m_Rotation = angle(Dir) + pi;
	}
	Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookChain);
	Graphics()->RenderQuadContainerAsSpriteMultiple(m_WeaponEmoteQuadContainerIndex, QuadOffset, HookChainCount, s_aHookChainRenderInfo);

	Graphics()->QuadsSetRotation(0);
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);

	RenderHand(&RenderInfo, Position, normalize(HookPos - Pos), -pi / 2, vec2(20, 0), Alpha);
}

void CPlayers::RenderPlayer(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	const CTeeRenderInfo *pRenderInfo,
	int ClientId,
	float Intra)
{
	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	vec2 Position;
	if(in_range(ClientId, MAX_CLIENTS - 1))
		Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	else
		Position = mix(vec2(Prev.m_X, Prev.m_Y), vec2(Player.m_X, Player.m_Y), Intra);

	if(!ScreenRect.Inside(Position))
		return;

	CTeeRenderInfo RenderInfo = *pRenderInfo;

	const bool Paused = GameClient()->IsWorldPaused() || GameClient()->IsDemoPlaybackPaused();
	bool Local = GameClient()->m_Snap.m_LocalClientId == ClientId;
	if(Local)
	{
		Position.x += ModWalkShift(Position.x); // lost_rocket: walks over to the podium parts during the laser mod
		Position.x += LeverWalkShift(Position.x); // and up to the lever and back with it
	}
	bool OtherTeam = GameClient()->IsOtherTeam(ClientId);
	float Alpha = (OtherTeam || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	if(ClientId == -2) // ghost
		Alpha = g_Config.m_ClRaceGhostAlpha / 100.0f;
	if(ClientId == -3) // TexStudio: a player of another server (watch servers) drawn like a real one
		Alpha = 1.0f;
	// TODO: snd_game_volume_others
	const float Volume = 1.0f;

	// set size
	RenderInfo.m_Size = 64.0f;

	if(ClientId >= 0)
		Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);

	static float s_LastGameTickTime = Client()->GameTickTime(g_Config.m_ClDummy);
	static float s_LastPredIntraTick = Client()->PredIntraGameTick(g_Config.m_ClDummy);
	if(!Paused)
	{
		s_LastGameTickTime = Client()->GameTickTime(g_Config.m_ClDummy);
		s_LastPredIntraTick = Client()->PredIntraGameTick(g_Config.m_ClDummy);
	}

	bool PredictLocalWeapons = false;
	float AttackTime = (Client()->PrevGameTick(g_Config.m_ClDummy) - Player.m_AttackTick) / (float)Client()->GameTickSpeed() + Client()->GameTickTime(g_Config.m_ClDummy);
	float LastAttackTime = (Client()->PrevGameTick(g_Config.m_ClDummy) - Player.m_AttackTick) / (float)Client()->GameTickSpeed() + s_LastGameTickTime;
	if(ClientId >= 0 && GameClient()->m_aClients[ClientId].m_IsPredictedLocal && GameClient()->AntiPingGunfire())
	{
		PredictLocalWeapons = true;
		AttackTime = (Client()->PredIntraGameTick(g_Config.m_ClDummy) + (Client()->PredGameTick(g_Config.m_ClDummy) - 1 - Player.m_AttackTick)) / (float)Client()->GameTickSpeed();
		LastAttackTime = (s_LastPredIntraTick + (Client()->PredGameTick(g_Config.m_ClDummy) - 1 - Player.m_AttackTick)) / (float)Client()->GameTickSpeed();
	}
	float AttackTicksPassed = AttackTime * (float)Client()->GameTickSpeed();

	float Angle = GetPlayerTargetAngle(&Prev, &Player, ClientId, Intra);

	vec2 Direction = direction(Angle);
	vec2 Vel = mix(vec2(Prev.m_VelX / 256.0f, Prev.m_VelY / 256.0f), vec2(Player.m_VelX / 256.0f, Player.m_VelY / 256.0f), Intra);

	GameClient()->m_Flow.Add(Position, Vel * 100.0f, 10.0f);

	RenderInfo.m_GotAirJump = Player.m_Jumped & 2 ? false : true;

	RenderInfo.m_FeetFlipped = false;

	bool Stationary = Player.m_VelX <= 1 && Player.m_VelX >= -1;
	bool InAir = !Collision()->CheckPoint(Player.m_X, Player.m_Y + 16);
	bool Running = Player.m_VelX >= 5000 || Player.m_VelX <= -5000;
	bool WantOtherDir = (Player.m_Direction == -1 && Vel.x > 0) || (Player.m_Direction == 1 && Vel.x < 0);
	bool Inactive = ClientId >= 0 && (GameClient()->m_aClients[ClientId].m_Afk || GameClient()->m_aClients[ClientId].m_Paused);

	// evaluate animation
	float WalkTime = std::fmod(Position.x, 100.0f) / 100.0f;
	float RunTime = std::fmod(Position.x, 200.0f) / 200.0f;

	// Don't do a moon walk outside the left border
	if(WalkTime < 0.0f)
		WalkTime += 1.0f;
	if(RunTime < 0.0f)
		RunTime += 1.0f;

	CAnimState State;
	State.Set(&g_pData->m_aAnimations[ANIM_BASE], 0.0f);

	if(InAir)
	{
		State.Add(&g_pData->m_aAnimations[ANIM_INAIR], 0.0f, 1.0f); // TODO: some sort of time here
	}
	else if(Stationary)
	{
		if(Inactive)
		{
			State.Add(Direction.x < 0.0f ? &g_pData->m_aAnimations[ANIM_SIT_LEFT] : &g_pData->m_aAnimations[ANIM_SIT_RIGHT], 0.0f, 1.0f); // TODO: some sort of time here
			RenderInfo.m_FeetFlipped = true;
		}
		else
		{
			State.Add(&g_pData->m_aAnimations[ANIM_IDLE], 0.0f, 1.0f); // TODO: some sort of time here
		}
	}
	else if(!WantOtherDir)
	{
		if(Running)
			State.Add(Player.m_VelX < 0 ? &g_pData->m_aAnimations[ANIM_RUN_LEFT] : &g_pData->m_aAnimations[ANIM_RUN_RIGHT], RunTime, 1.0f);
		else
			State.Add(&g_pData->m_aAnimations[ANIM_WALK], WalkTime, 1.0f);
	}

	const float HammerAnimationTimeScale = 5.0f;
	if(Player.m_Weapon == WEAPON_HAMMER)
		State.Add(&g_pData->m_aAnimations[ANIM_HAMMER_SWING], std::clamp(LastAttackTime * HammerAnimationTimeScale, 0.0f, 1.0f), 1.0f);
	if(Player.m_Weapon == WEAPON_NINJA)
		State.Add(&g_pData->m_aAnimations[ANIM_NINJA_SWING], std::clamp(LastAttackTime * 2.0f, 0.0f, 1.0f), 1.0f);

	// do skidding
	if(!InAir && WantOtherDir && length(Vel * 50) > 500.0f)
		GameClient()->m_Effects.SkidTrail(Position, Vel, Player.m_Direction, Alpha, Volume);

	// draw gun
	if(Player.m_Weapon >= 0)
	{
		if(!(RenderInfo.m_TeeRenderFlags & TEE_NO_WEAPON))
		{
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);

			// normal weapons
			int CurrentWeapon = std::clamp(Player.m_Weapon, 0, NUM_WEAPONS - 1);
			Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[CurrentWeapon]);
			int QuadOffset = CurrentWeapon * 2 + (Direction.x < 0.0f ? 1 : 0);

			float Recoil = 0.0f;
			vec2 WeaponPosition;
			bool IsSit = Inactive && !InAir && Stationary;
			bool CraftDrawn = false; // the craft animation draws the launcher and the hands itself

			if(Player.m_Weapon == WEAPON_HAMMER)
			{
				// static position for hammer
				WeaponPosition = Position + vec2(State.GetAttach()->m_X, State.GetAttach()->m_Y);
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(Direction.x < 0.0f)
					WeaponPosition.x -= g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx;
				if(IsSit)
					WeaponPosition.y += 3.0f;

				// if active and attack is under way, bash stuffs
				if(!Inactive || LastAttackTime * HammerAnimationTimeScale < 1.0f)
				{
					if(Direction.x < 0)
						Graphics()->QuadsSetRotation(-pi / 2.0f - State.GetAttach()->m_Angle * pi * 2.0f);
					else
						Graphics()->QuadsSetRotation(-pi / 2.0f + State.GetAttach()->m_Angle * pi * 2.0f);
				}
				else
				{
					Graphics()->QuadsSetRotation(Direction.x < 0.0f ? 100.0f : 500.0f);
				}

				Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);
			}
			else if(Player.m_Weapon == WEAPON_NINJA)
			{
				WeaponPosition = Position;
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(IsSit)
					WeaponPosition.y += 3.0f;

				if(Direction.x < 0.0f)
				{
					Graphics()->QuadsSetRotation(-pi / 2 - State.GetAttach()->m_Angle * pi * 2.0f);
					WeaponPosition.x -= g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx;
					GameClient()->m_Effects.PowerupShine(WeaponPosition + vec2(32.0f, 0.0f), vec2(32.0f, 12.0f), Alpha);
				}
				else
				{
					Graphics()->QuadsSetRotation(-pi / 2 + State.GetAttach()->m_Angle * pi * 2.0f);
					GameClient()->m_Effects.PowerupShine(WeaponPosition - vec2(32.0f, 0.0f), vec2(32.0f, 12.0f), Alpha);
				}
				Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);

				// HADOKEN
				if(AttackTime <= 1.0f / 6.0f && g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles)
				{
					int IteX = rand() % g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles;
					static int s_LastIteX = IteX;
					if(Paused)
					{
						IteX = s_LastIteX;
					}
					else
					{
						s_LastIteX = IteX;
					}
					if(g_pData->m_Weapons.m_aId[CurrentWeapon].m_aSpriteMuzzles[IteX])
					{
						vec2 HadokenDirection;
						if(PredictLocalWeapons || ClientId < 0)
							HadokenDirection = vec2(pPlayerChar->m_X, pPlayerChar->m_Y) - vec2(pPrevChar->m_X, pPrevChar->m_Y);
						else
							HadokenDirection = vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_Y) - vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_Y);
						float HadokenAngle = 0.0f;
						if(absolute(HadokenDirection.x) > 0.0001f || absolute(HadokenDirection.y) > 0.0001f)
						{
							HadokenDirection = normalize(HadokenDirection);
							HadokenAngle = angle(HadokenDirection);
						}
						else
						{
							HadokenDirection = vec2(1.0f, 0.0f);
						}
						Graphics()->QuadsSetRotation(HadokenAngle);
						QuadOffset = IteX * 2;
						WeaponPosition = Position;
						float OffsetX = g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsetx;
						WeaponPosition -= HadokenDirection * OffsetX;
						Graphics()->TextureSet(GameClient()->m_GameSkin.m_aaSpriteWeaponsMuzzles[CurrentWeapon][IteX]);
						Graphics()->RenderQuadContainerAsSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[CurrentWeapon], QuadOffset, WeaponPosition.x, WeaponPosition.y);
					}
				}
			}
			else
			{
				// TODO: should be an animation
				Recoil = 0.0f;
				float a = AttackTicksPassed / 5.0f;
				if(a < 1.0f)
					Recoil = std::sin(a * pi);
				WeaponPosition = Position + Direction * g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx - Direction * Recoil * 10.0f;
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(IsSit)
					WeaponPosition.y += 3.0f;
				if(Player.m_Weapon == WEAPON_GUN && g_Config.m_ClOldGunPosition)
					WeaponPosition.y -= 8.0f;
				Graphics()->QuadsSetRotation(State.GetAttach()->m_Angle * pi * 2.0f + Angle);
				if(Local && (Player.m_Weapon == WEAPON_GRENADE || Player.m_Weapon == WEAPON_LASER) && RenderCraftWeapon(&RenderInfo, Player.m_Weapon, Position, WeaponPosition, Direction, State.GetAttach()->m_Angle * pi * 2.0f + Angle, Alpha))
					CraftDrawn = true;
				else
					Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);
			}

			if(Player.m_Weapon == WEAPON_GUN || Player.m_Weapon == WEAPON_SHOTGUN)
			{
				// check if we're firing stuff
				if(g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles) // prev.attackticks)
				{
					float AlphaMuzzle = 0.0f;
					if(AttackTicksPassed < g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleduration + 3.0f)
					{
						float t = AttackTicksPassed / g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleduration;
						AlphaMuzzle = mix(2.0f, 0.0f, std::clamp(t, 0.0f, 1.0f));
					}

					int IteX = rand() % g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles;
					static int s_LastIteX = IteX;
					if(Paused)
					{
						IteX = s_LastIteX;
					}
					else
					{
						s_LastIteX = IteX;
					}
					if(AlphaMuzzle > 0.0f && g_pData->m_Weapons.m_aId[CurrentWeapon].m_aSpriteMuzzles[IteX])
					{
						float OffsetY = -g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsety;
						QuadOffset = IteX * 2 + (Direction.x < 0.0f ? 1 : 0);
						if(Direction.x < 0.0f)
							OffsetY = -OffsetY;

						vec2 DirectionY(-Direction.y, Direction.x);
						vec2 MuzzlePos = WeaponPosition + Direction * g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsetx + DirectionY * OffsetY;
						Graphics()->TextureSet(GameClient()->m_GameSkin.m_aaSpriteWeaponsMuzzles[CurrentWeapon][IteX]);
						Graphics()->RenderQuadContainerAsSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[CurrentWeapon], QuadOffset, MuzzlePos.x, MuzzlePos.y);
					}
				}
			}
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
			Graphics()->QuadsSetRotation(0.0f);

			switch(Player.m_Weapon)
			{
			case WEAPON_GUN: RenderHand(&RenderInfo, WeaponPosition, Direction, -3.0f * pi / 4.0f, vec2(-15.0f, 4.0f), Alpha); break;
			case WEAPON_SHOTGUN: RenderHand(&RenderInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-5.0f, 4.0f), Alpha); break;
			case WEAPON_GRENADE:
				if(!CraftDrawn)
					RenderHand(&RenderInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
				break;
			}
		}
	}

	// render the "shadow" tee
	if(g_Config.m_ClUnpredictedShadow == 3 || (Local && g_Config.m_ClUnpredictedShadow == 1) || (!Local && g_Config.m_ClUnpredictedShadow == 2))
	{
		vec2 ShadowPosition = Position;
		if(ClientId >= 0)
			ShadowPosition = mix(
				vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_Y),
				vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_Y),
				Client()->IntraGameTick(g_Config.m_ClDummy));

		RenderTools()->RenderTee(&State, &RenderInfo, Player.m_Emote, Direction, ShadowPosition, g_Config.m_ClUnpredictedShadowAlpha / 100.f); // render ghost
	}

	if(Local)
		CraftFeet(&State, WalkTime);
	const vec2 TeePosition = Local ? Position + vec2(CraftTeeShift(), 0.0f) : Position; // steps right while hammering
	RenderTools()->RenderTee(&State, &RenderInfo, Player.m_Emote, Direction, TeePosition, Alpha);
	if(Local)
		RenderLeverHand(&RenderInfo, TeePosition, Alpha);

	float TeeAnimScale, TeeBaseSize;
	CRenderTools::GetRenderTeeAnimScaleAndBaseSize(&RenderInfo, TeeAnimScale, TeeBaseSize);
	vec2 BodyPos = Position + vec2(State.GetBody()->m_X, State.GetBody()->m_Y) * TeeAnimScale;
	if(RenderInfo.m_TeeRenderFlags & TEE_EFFECT_FROZEN)
	{
		GameClient()->m_Effects.FreezingFlakes(BodyPos, vec2(32, 32), Alpha);
	}
	if(RenderInfo.m_TeeRenderFlags & TEE_EFFECT_SPARKLE)
	{
		GameClient()->m_Effects.SparkleTrail(BodyPos, Alpha);
	}

	if(ClientId < 0)
		return;

	int QuadOffsetToEmoticon = NUM_WEAPONS * 2 + 2 + 2;
	if((Player.m_PlayerFlags & PLAYERFLAG_CHATTING) && !GameClient()->m_aClients[ClientId].m_Afk)
	{
		int CurEmoticon = (SPRITE_DOTDOT - SPRITE_OOP);
		Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[CurEmoticon]);
		int QuadOffset = QuadOffsetToEmoticon + CurEmoticon;
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x + 24.f, Position.y - 40.f);

		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
		Graphics()->QuadsSetRotation(0);
	}

	if(g_Config.m_ClAfkEmote && GameClient()->m_aClients[ClientId].m_Afk && ClientId != GameClient()->m_aLocalIds[!g_Config.m_ClDummy])
	{
		int CurEmoticon = (SPRITE_ZZZ - SPRITE_OOP);
		Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[CurEmoticon]);
		int QuadOffset = QuadOffsetToEmoticon + CurEmoticon;
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x + 24.f, Position.y - 40.f);

		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
		Graphics()->QuadsSetRotation(0);
	}

	if(g_Config.m_ClShowEmotes && !GameClient()->m_aClients[ClientId].m_EmoticonIgnore && GameClient()->m_aClients[ClientId].m_EmoticonStartTick != -1)
	{
		float SinceStart = (Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_aClients[ClientId].m_EmoticonStartTick) + (Client()->IntraGameTickSincePrev(g_Config.m_ClDummy) - GameClient()->m_aClients[ClientId].m_EmoticonStartFraction);
		float FromEnd = (2 * Client()->GameTickSpeed()) - SinceStart;

		if(0 <= SinceStart && FromEnd > 0)
		{
			float a = 1;

			if(FromEnd < Client()->GameTickSpeed() / 5)
				a = FromEnd / (Client()->GameTickSpeed() / 5.0f);

			float h = 1;
			if(SinceStart < Client()->GameTickSpeed() / 10)
				h = SinceStart / (Client()->GameTickSpeed() / 10.0f);

			float Wiggle = 0;
			if(SinceStart < Client()->GameTickSpeed() / 5)
				Wiggle = SinceStart / (Client()->GameTickSpeed() / 5.0f);

			float WiggleAngle = std::sin(2 * pi * Wiggle);

			Graphics()->QuadsSetRotation(pi / 6 * WiggleAngle);

			Graphics()->SetColor(1.0f, 1.0f, 1.0f, a * Alpha);
			// client_datas::emoticon is an offset from the first emoticon
			int QuadOffset = QuadOffsetToEmoticon + GameClient()->m_aClients[ClientId].m_Emoticon;
			Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[GameClient()->m_aClients[ClientId].m_Emoticon]);
			Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x, Position.y - 23.f - 32.f * h, 1.f, (64.f * h) / 64.f);

			Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
			Graphics()->QuadsSetRotation(0);
		}
	}
}

inline bool CPlayers::IsPlayerInfoAvailable(int ClientId) const
{
	return GameClient()->m_Snap.m_aCharacters[ClientId].m_Active &&
	       GameClient()->m_Snap.m_apPrevPlayerInfos[ClientId] != nullptr &&
	       GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr;
}

void CPlayers::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	// update render info for ninja
	CTeeRenderInfo aRenderInfo[MAX_CLIENTS];
	const bool IsTeamPlay = GameClient()->IsTeamPlay();
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		aRenderInfo[i] = GameClient()->m_aClients[i].m_RenderInfo;
		aRenderInfo[i].m_TeeRenderFlags = 0;

		// predict freeze skin only for local players
		bool Frozen = false;
		if(i == GameClient()->m_aLocalIds[0] || i == GameClient()->m_aLocalIds[1])
		{
			if(GameClient()->m_aClients[i].m_Predicted.m_FreezeEnd != 0)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN | TEE_NO_WEAPON;
			if(GameClient()->m_aClients[i].m_Predicted.m_LiveFrozen)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN;
			if(GameClient()->m_aClients[i].m_Predicted.m_Invincible)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_SPARKLE;

			Frozen = GameClient()->m_aClients[i].m_Predicted.m_FreezeEnd != 0;
		}
		else
		{
			if(GameClient()->m_aClients[i].m_FreezeEnd != 0)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN | TEE_NO_WEAPON;
			if(GameClient()->m_aClients[i].m_LiveFrozen)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN;
			if(GameClient()->m_aClients[i].m_Invincible)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_SPARKLE;

			Frozen = GameClient()->m_Snap.m_aCharacters[i].m_HasExtendedData && GameClient()->m_Snap.m_aCharacters[i].m_ExtendedData.m_FreezeEnd != 0;
		}

		if((GameClient()->m_aClients[i].m_RenderCur.m_Weapon == WEAPON_NINJA || (Frozen && !GameClient()->m_GameInfo.m_NoSkinChangeForFrozen)) && g_Config.m_ClShowNinja)
		{
			// change the skin for the player to the ninja
			aRenderInfo[i].m_aSixup[g_Config.m_ClDummy].Reset();
			aRenderInfo[i].ApplySkin(NinjaTeeRenderInfo()->TeeRenderInfo());
			aRenderInfo[i].m_CustomColoredSkin = IsTeamPlay;
			if(!IsTeamPlay)
			{
				aRenderInfo[i].m_ColorBody = ColorRGBA(1, 1, 1);
				aRenderInfo[i].m_ColorFeet = ColorRGBA(1, 1, 1);
			}
		}
	}

	// get screen edges to avoid rendering offscreen
	CScreenRect ScreenRect = Graphics()->GetScreen();
	// expand the edges to prevent popping in/out onscreen
	//
	// it is assumed that the tee, all its weapons, and emotes fit into a 200x200 box centered on the tee
	// this may need to be changed or calculated differently in the future
	constexpr float PlayerBorderBuffer = 100.0f;
	ScreenRect.Expand(PlayerBorderBuffer);

	// render everyone else's hook, then our own
	const int LocalClientId = GameClient()->m_Snap.m_LocalClientId;
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(ClientId == LocalClientId || !IsPlayerInfoAvailable(ClientId))
		{
			continue;
		}
		RenderHook(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, &aRenderInfo[ClientId], ClientId);
	}
	if(LocalClientId != -1 && IsPlayerInfoAvailable(LocalClientId))
	{
		const CGameClient::CClientData *pLocalClientData = &GameClient()->m_aClients[LocalClientId];
		RenderHook(ScreenRect, &pLocalClientData->m_RenderPrev, &pLocalClientData->m_RenderCur, &aRenderInfo[LocalClientId], LocalClientId);
	}

	// render spectating players
	for(const auto &Client : GameClient()->m_aClients)
	{
		if(!Client.m_SpecCharPresent)
		{
			continue;
		}

		const int ClientId = Client.ClientId();
		// texstudio: the own /spec mark is not drawn (it sits in the middle of the screen, behind the watched tee)
		if(ClientId >= 0 && ClientId == GameClient()->m_Snap.m_LocalClientId && GameClient()->Client()->State() != IClient::STATE_DEMOPLAYBACK)
			continue;
		float Alpha = (GameClient()->IsOtherTeam(ClientId) || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.f : 1.f;
		if(ClientId == -2) // ghost
		{
			Alpha = g_Config.m_ClRaceGhostAlpha / 100.f;
		}
		if(ClientId == -3) // TexStudio: a player of another server drawn like a real one
			Alpha = 1.0f;
		if(!ScreenRect.Inside(Client.m_SpecChar))
			continue;
		RenderTools()->RenderTee(CAnimState::GetIdle(), &SpectatorTeeRenderInfo()->TeeRenderInfo(), EMOTE_BLINK, vec2(1, 0), Client.m_SpecChar, Alpha);
	}

	RenderLever(); // behind the tees

	// render everyone else's tee, then either our own or the tee we are spectating.
	const int RenderLastId = (GameClient()->m_Snap.m_SpecInfo.m_SpectatorId != SPEC_FREEVIEW && GameClient()->m_Snap.m_SpecInfo.m_Active) ? GameClient()->m_Snap.m_SpecInfo.m_SpectatorId : LocalClientId;

	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(ClientId == RenderLastId || !IsPlayerInfoAvailable(ClientId))
		{
			continue;
		}

		RenderHookCollLine(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, ClientId);
		RenderPlayer(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, &aRenderInfo[ClientId], ClientId);
	}
	if(RenderLastId != -1 && IsPlayerInfoAvailable(RenderLastId))
	{
		const CGameClient::CClientData *pClientData = &GameClient()->m_aClients[RenderLastId];
		RenderHookCollLine(ScreenRect, &pClientData->m_RenderPrev, &pClientData->m_RenderCur, RenderLastId);
		RenderPlayer(ScreenRect, &pClientData->m_RenderPrev, &pClientData->m_RenderCur, &aRenderInfo[RenderLastId], RenderLastId);
	}

	RenderCraftGround(); // in front of the tees, so the parts are not hidden behind a tee standing on them
}

void CPlayers::CreateNinjaTeeRenderInfo()
{
	CTeeRenderInfo NinjaTeeRenderInfo;
	NinjaTeeRenderInfo.m_Size = 64.0f;
	CSkinDescriptor NinjaSkinDescriptor;
	NinjaSkinDescriptor.m_Flags |= CSkinDescriptor::FLAG_SIX;
	str_copy(NinjaSkinDescriptor.m_aSkinName, "x_ninja");
	m_pNinjaTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(NinjaTeeRenderInfo, NinjaSkinDescriptor);
}

void CPlayers::CreateSpectatorTeeRenderInfo()
{
	CTeeRenderInfo SpectatorTeeRenderInfo;
	SpectatorTeeRenderInfo.m_Size = 64.0f;
	CSkinDescriptor SpectatorSkinDescriptor;
	SpectatorSkinDescriptor.m_Flags |= CSkinDescriptor::FLAG_SIX;
	str_copy(SpectatorSkinDescriptor.m_aSkinName, "x_spec");
	m_pSpectatorTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(SpectatorTeeRenderInfo, SpectatorSkinDescriptor);
}

void CPlayers::OnInit()
{
	m_WeaponEmoteQuadContainerIndex = Graphics()->CreateQuadContainer(false);

	Graphics()->SetColor(1.f, 1.f, 1.f, 1.f);

	for(int i = 0; i < NUM_WEAPONS; ++i)
	{
		float ScaleX, ScaleY;
		Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[i].m_pSpriteBody, ScaleX, ScaleY);
		Graphics()->QuadsSetSubset(0, 0, 1, 1);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY);
		Graphics()->QuadsSetSubset(0, 1, 1, 0);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY);
	}
	float ScaleX, ScaleY;

	// at the end the hand
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 20.f);
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 20.f);

	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, -12.f, -8.f, 24.f, 16.f);
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, -12.f, -8.f, 24.f, 16.f);

	for(int i = 0; i < NUM_EMOTICONS; ++i)
	{
		Graphics()->QuadsSetSubset(0, 0, 1, 1);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 64.f);
	}
	Graphics()->QuadContainerUpload(m_WeaponEmoteQuadContainerIndex);

	for(int i = 0; i < NUM_WEAPONS; ++i)
	{
		m_aWeaponSpriteMuzzleQuadContainerIndex[i] = Graphics()->CreateQuadContainer(false);
		for(int n = 0; n < g_pData->m_Weapons.m_aId[i].m_NumSpriteMuzzles; ++n)
		{
			if(g_pData->m_Weapons.m_aId[i].m_aSpriteMuzzles[n])
			{
				if(i == WEAPON_GUN || i == WEAPON_SHOTGUN)
				{
					// TODO: hardcoded for now to get the same particle size as before
					Graphics()->GetSpriteScaleImpl(96, 64, ScaleX, ScaleY);
				}
				else
				{
					Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[i].m_aSpriteMuzzles[n], ScaleX, ScaleY);
				}
			}

			float SWidth = (g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX) * (4.0f / 3.0f);
			float SHeight = g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY;

			Graphics()->QuadsSetSubset(0, 0, 1, 1);
			if(WEAPON_NINJA == i)
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], 160.f * ScaleX, 160.f * ScaleY);
			else
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], SWidth, SHeight);

			Graphics()->QuadsSetSubset(0, 1, 1, 0);
			if(WEAPON_NINJA == i)
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], 160.f * ScaleX, 160.f * ScaleY);
			else
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], SWidth, SHeight);
		}
		Graphics()->QuadContainerUpload(m_aWeaponSpriteMuzzleQuadContainerIndex[i]);
	}

	Graphics()->QuadsSetSubset(0.f, 0.f, 1.f, 1.f);
	Graphics()->QuadsSetRotation(0.f);

	CreateNinjaTeeRenderInfo();
	CreateSpectatorTeeRenderInfo();
	LoadCraftTexture();
}

// ---------- lost_rocket: crafting the new grenade launcher ----------

// craft_weapon.png (899x274): the finished launcher. craft_parts.png (898x257): the parts it has and the old one not.
static constexpr float CRAFT_IMG_W = 899.0f, CRAFT_IMG_H = 274.0f;
static constexpr float CRAFT_PARTS_W = 898.0f, CRAFT_PARTS_H = 257.0f;
// where each part is in craft_parts.png
static constexpr float s_aaCraftPartSrc[][4] = {
	{10.0f, 91.0f, 155.0f, 235.0f}, // star emblem
	{245.0f, 47.0f, 517.0f, 99.0f}, // top plate
	{568.0f, 5.0f, 629.0f, 61.0f}, // pink ticks
	{780.0f, 23.0f, 898.0f, 236.0f}, // end block
};
// where it goes on the launcher, in craft_weapon.png pixels
static constexpr float s_aaCraftParts[][4] = {
	{100.0f, 58.0f, 245.0f, 202.0f},
	{328.0f, 4.0f, 600.0f, 56.0f},
	{705.0f, 38.0f, 766.0f, 94.0f},
	{758.0f, 40.0f, 876.0f, 253.0f},
};
static constexpr int NUM_CRAFT_PARTS = std::size(s_aaCraftParts);
static constexpr float CRAFT_GRAB = 0.35f; // launcher goes to the front, both hands on it
static constexpr float CRAFT_FLY = 0.35f; // a part flies up from the ground
static constexpr float CRAFT_HIT = 0.35f; // the hammer knocks it on
static constexpr float CRAFT_MERGE = 0.35f; // everything melts into the new launcher
static constexpr float CRAFT_BACK = 0.3f; // back into the normal hold
static constexpr float CRAFT_TOTAL = CRAFT_GRAB + NUM_CRAFT_PARTS * (CRAFT_FLY + CRAFT_HIT) + CRAFT_MERGE + CRAFT_BACK;
// taking it apart again (its own animation): the parts come loose and the tee pulls them off one by one into himself
static constexpr float UNDO_GRAB = 0.3f; // laser goes to the front
static constexpr float UNDO_SPLIT = 0.4f; // shakes in the hands, a flash: the old launcher with the parts loose on it
static constexpr float UNDO_PULL = 0.4f; // the hand pulls one part off and tosses it into the tee
static constexpr float UNDO_TWIRL = 0.4f; // the bare launcher is tossed up, spins once and is caught
static constexpr float UNDO_BACK = 0.3f;
static constexpr float UNDO_TOTAL = UNDO_GRAB + UNDO_SPLIT + NUM_CRAFT_PARTS * UNDO_PULL + UNDO_TWIRL + UNDO_BACK; // + UndoExtra()
static constexpr int NUM_MOD_PARTS = 3; // laser mod: ring and two bars, pulled off first when it is modded (in UndoExtra)
static constexpr int MAX_UNDO_PULLS = NUM_MOD_PARTS + NUM_CRAFT_PARTS;
// laser mod: the tee puts it together by hand: laser to the front, walks to each part, takes it and presses it on, walks back.
// When the tee carries the parts (taken apart before) they come out of the tee itself and there is no walking (ModWalk())
static constexpr float MOD_GRAB = 0.3f;
static constexpr float MOD_WALK = 0.4f; // walks over to the next part (or back at the end)
static constexpr float MOD_WALK_CARRIED = 0.12f; // only a short pause
static constexpr float MOD_PICK = 0.25f; // the free hand goes down and takes it from the podium
static constexpr float MOD_FIT = 0.4f; // carries it up to the laser and presses it on
static constexpr float MOD_BACK = 0.3f;
static float ModTotal(float Walk) { return MOD_GRAB + NUM_MOD_PARTS * (Walk + MOD_PICK + MOD_FIT) + Walk + MOD_BACK; }
static float ModPartStart(int i, float Walk) { return MOD_GRAB + i * (Walk + MOD_PICK + MOD_FIT); }
static float UndoPullStart(int k, float Extra) { return UNDO_GRAB + Extra + UNDO_SPLIT + k * UNDO_PULL; } // the k-th pull takes part NUM_CRAFT_PARTS - 1 - k
// leaning back on the yank, 0..1 over one pull
static float UndoYank(float u)
{
	if(u < 0.45f || u >= 0.85f)
		return 0.0f;
	if(u < 0.58f)
		return (u - 0.45f) / 0.13f;
	return 1.0f - (u - 0.58f) / 0.27f;
}
static constexpr float CRAFT_GROUND_SCALE = 1.0f; // same size as on the launcher
static const vec2 s_CraftGround = vec2(564 * 32.0f + 16.0f, 405 * 32.0f); // parts lie on the ground at tile 564, 404

static float CraftSmooth(float t)
{
	t = std::clamp(t, 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}
static void CraftGunSize(float &GunW, float &GunH);
static float CraftFlyStart(int i);
static vec2 ModPartOnGun(int i, float GunW, float GunH);
// how far the tee steps right so the hand reaches part i on the launcher
static float CraftReach(int i)
{
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	const float Slot = 34.0f + ((s_aaCraftParts[i][0] + s_aaCraftParts[i][2]) / 2.0f / CRAFT_IMG_W - 0.5f) * GunW;
	return std::max(0.0f, Slot - 30.0f);
}
// turn that brings the aimed weapon level, pointing right
static float CraftFrontTurn(float Rotation)
{
	float Diff = std::fmod(-Rotation, 2.0f * pi);
	if(Diff > pi)
		Diff -= 2.0f * pi;
	if(Diff < -pi)
		Diff += 2.0f * pi;
	return Diff;
}

void CPlayers::LoadCraftTexture()
{
	m_CraftTexture = LoadCraftPng("lost_rocket/craft_weapon.png");
	m_CraftPartsTexture = LoadCraftPng("lost_rocket/craft_parts.png");
	m_LeverBaseTexture = LoadCraftPng("lost_rocket/lever_base.png");
	m_LeverHandleTexture = LoadCraftPng("lost_rocket/lever_handle.png");
}

IGraphics::CTextureHandle CPlayers::LoadCraftPng(const char *pPath)
{
	CImageInfo Image;
	if(!Graphics()->LoadPng(Image, pPath, IStorage::TYPE_ALL))
		return IGraphics::CTextureHandle();
	// RGB without alpha: the white around the outline becomes transparent (flood fill from the border)
	CImageInfo Rgba;
	Rgba.m_Width = Image.m_Width;
	Rgba.m_Height = Image.m_Height;
	Rgba.m_Format = CImageInfo::FORMAT_RGBA;
	Rgba.Allocate();
	const size_t W = Image.m_Width, H = Image.m_Height, Px = Image.PixelSize();
	for(size_t i = 0; i < W * H; i++)
	{
		Rgba.m_pData[i * 4 + 0] = Image.m_pData[i * Px + 0];
		Rgba.m_pData[i * 4 + 1] = Image.m_pData[i * Px + 1];
		Rgba.m_pData[i * 4 + 2] = Image.m_pData[i * Px + 2];
		Rgba.m_pData[i * 4 + 3] = Px == 4 ? Image.m_pData[i * Px + 3] : 255;
	}
	Image.Free();
	auto Light = [&](size_t i) { return Rgba.m_pData[i * 4 + 3] != 0 && Rgba.m_pData[i * 4] > 200 && Rgba.m_pData[i * 4 + 1] > 200 && Rgba.m_pData[i * 4 + 2] > 200; };
	std::vector<size_t> vStack;
	for(size_t x = 0; x < W; x++)
	{
		vStack.push_back(x);
		vStack.push_back((H - 1) * W + x);
	}
	for(size_t y = 0; y < H; y++)
	{
		vStack.push_back(y * W);
		vStack.push_back(y * W + W - 1);
	}
	while(!vStack.empty())
	{
		const size_t i = vStack.back();
		vStack.pop_back();
		if(!Light(i))
			continue;
		Rgba.m_pData[i * 4 + 3] = 0;
		const size_t x = i % W, y = i / W;
		if(x > 0)
			vStack.push_back(i - 1);
		if(x + 1 < W)
			vStack.push_back(i + 1);
		if(y > 0)
			vStack.push_back(i - W);
		if(y + 1 < H)
			vStack.push_back(i + W);
	}
	return Graphics()->LoadTextureRawMove(Rgba, 0, pPath);
}

float CPlayers::UndoExtra() const { return m_UndoMod ? NUM_MOD_PARTS * UNDO_PULL : 0.0f; }
float CPlayers::ModWalk() const { return m_ModCarried ? MOD_WALK_CARRIED : MOD_WALK; }

int CPlayers::UndoPulls(float *pStart, float *pReach) const
{
	// every pull of the take-apart in order: the mod parts first (if modded), then the launcher parts from the end block back
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	int n = 0;
	if(m_UndoMod)
		for(int i = 0; i < NUM_MOD_PARTS; i++, n++)
		{
			pStart[n] = UNDO_GRAB + i * UNDO_PULL;
			pReach[n] = std::max(0.0f, 34.0f + ModPartOnGun(i, GunW, GunH).x - 30.0f);
		}
	for(int k = 0; k < NUM_CRAFT_PARTS; k++, n++)
	{
		pStart[n] = UndoPullStart(k, UndoExtra());
		pReach[n] = CraftReach(NUM_CRAFT_PARTS - 1 - k);
	}
	return n;
}

float CPlayers::CraftTime()
{
	if(m_CraftStart < 0.0f)
		return -1.0f;
	const float T = Client()->LocalTime() - m_CraftStart;
	if(T < 0.0f)
		return -1.0f;
	// rebuilding with the mod parts in the tee: the laser stays in front and the mod goes on right away
	const bool ModNext = !m_CraftReverse && m_ModCarried;
	// the weapon switch is asked for a bit before the end (it takes a moment to arrive); the animation draws the weapon
	// itself until then, and after it the new one is shown until the switch is there (m_CraftShowWeapon)
	constexpr float SWITCH_EARLY = 0.15f;
	if(!m_CraftSwitched && T >= (m_CraftReverse ? UNDO_TOTAL + UndoExtra() - UNDO_BACK : CRAFT_TOTAL - CRAFT_BACK) - SWITCH_EARLY)
	{
		m_CraftSwitched = true;
		if(m_CraftReverse)
		{
			// taken apart: back to the grenade launcher (4)
			m_CraftShowWeapon = WEAPON_GRENADE;
		}
		else
		{
			// the new launcher is weapon 5: laser, the grenade launcher stays on 4
			Client()->Rcon("laser");
			m_CraftShowWeapon = WEAPON_LASER;
		}
		m_CraftShowUntil = Client()->LocalTime() + 2.0f;
		GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = m_CraftShowWeapon + 1;
	}
	if(T >= (m_CraftReverse ? UNDO_TOTAL + UndoExtra() : (ModNext ? CRAFT_TOTAL - CRAFT_BACK : CRAFT_TOTAL)))
	{
		m_CraftStart = -1.0f;
		if(m_CraftReverse)
		{
			Client()->Rcon("unlaser");
		}
		else
		{
			m_Crafted = true;
			m_CraftCarried = true; // the ground is empty now, the tee keeps the parts
			if(ModNext)
			{
				m_ModStart = Client()->LocalTime() - MOD_GRAB; // already in front
				m_ModClicks = 0;
				m_ModShiftFrom = CraftReach(NUM_CRAFT_PARTS - 1);
			}
		}
		return -1.0f;
	}
	return T;
}

float CPlayers::CraftTeeShift()
{
	// while hammering the tee steps right along the launcher, so the hand stays close
	const float Tm = ModTime();
	if(Tm >= 0.0f)
		return m_ModShiftFrom * (1.0f - CraftSmooth((Tm - MOD_GRAB) / (ModWalk() + MOD_PICK))); // steps back after a rebuild
	const float T = CraftTime();
	if(T < 0.0f)
		return 0.0f;
	if(m_CraftReverse)
	{
		// steps to each part it pulls off and leans back on the yank, then back while it twirls the launcher
		float aStart[MAX_UNDO_PULLS], aReach[MAX_UNDO_PULLS];
		const int NumPulls = UndoPulls(aStart, aReach);
		float Shift = 0.0f;
		for(int j = 0; j < NumPulls; j++)
		{
			const float u = (T - aStart[j]) / UNDO_PULL;
			if(u < 0.0f)
				break;
			Shift = mix(Shift, aReach[j], CraftSmooth(u / 0.3f));
			if(u < 1.0f)
				Shift -= 5.0f * UndoYank(u);
		}
		const float TTwirl = UndoPullStart(NUM_CRAFT_PARTS, UndoExtra());
		if(T > TTwirl)
			Shift *= 1.0f - CraftSmooth((T - TTwirl) / UNDO_TWIRL);
		return Shift;
	}
	const float TBack = CRAFT_TOTAL - CRAFT_BACK;
	if(T > TBack)
		return CraftReach(NUM_CRAFT_PARTS - 1) * (1.0f - CraftSmooth((T - TBack) / CRAFT_BACK));
	float Shift = 0.0f;
	for(int i = 0; i < NUM_CRAFT_PARTS; i++)
	{
		if(T < CraftFlyStart(i))
			break;
		Shift = mix(Shift, CraftReach(i), CraftSmooth((T - CraftFlyStart(i)) / CRAFT_FLY));
	}
	return Shift;
}

void CPlayers::DrawCraftImage(vec2 Center, float Width, float Height, float Rotation, bool Flip, const float *pRect, float Alpha, ColorRGBA Color)
{
	const float u0 = pRect ? pRect[0] / CRAFT_IMG_W : 0.0f, v0 = pRect ? pRect[1] / CRAFT_IMG_H : 0.0f;
	const float u1 = pRect ? pRect[2] / CRAFT_IMG_W : 1.0f, v1 = pRect ? pRect[3] / CRAFT_IMG_H : 1.0f;
	Graphics()->TextureSet(m_CraftTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(Color.r, Color.g, Color.b, Color.a * Alpha);
	Graphics()->QuadsSetRotation(Rotation);
	if(Flip)
		Graphics()->QuadsSetSubset(u0, v1, u1, v0);
	else
		Graphics()->QuadsSetSubset(u0, v0, u1, v1);
	IGraphics::CQuadItem Quad(Center.x, Center.y, Width, Height);
	Graphics()->QuadsDraw(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->QuadsSetRotation(0.0f);
	Graphics()->QuadsSetSubset(0.0f, 0.0f, 1.0f, 1.0f);
}

void CPlayers::DrawCraftPart(int Part, vec2 Center, float Width, float Height, float Rotation, float Alpha)
{
	const float *pSrc = s_aaCraftPartSrc[Part];
	Graphics()->TextureSet(m_CraftPartsTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
	Graphics()->QuadsSetRotation(Rotation);
	Graphics()->QuadsSetSubset(pSrc[0] / CRAFT_PARTS_W, pSrc[1] / CRAFT_PARTS_H, pSrc[2] / CRAFT_PARTS_W, pSrc[3] / CRAFT_PARTS_H);
	IGraphics::CQuadItem Quad(Center.x, Center.y, Width, Height);
	Graphics()->QuadsDraw(&Quad, 1);
	Graphics()->QuadsEnd();
	Graphics()->QuadsSetRotation(0.0f);
	Graphics()->QuadsSetSubset(0.0f, 0.0f, 1.0f, 1.0f);
}

static vec2 CraftPartSize(int i, float GunW, float GunH)
{
	return vec2((s_aaCraftParts[i][2] - s_aaCraftParts[i][0]) / CRAFT_IMG_W * GunW, (s_aaCraftParts[i][3] - s_aaCraftParts[i][1]) / CRAFT_IMG_H * GunH);
}

static vec2 CraftPartOnGun(int i, vec2 GunCenter, float GunW, float GunH)
{
	return GunCenter + vec2(((s_aaCraftParts[i][0] + s_aaCraftParts[i][2]) / 2.0f / CRAFT_IMG_W - 0.5f) * GunW, ((s_aaCraftParts[i][1] + s_aaCraftParts[i][3]) / 2.0f / CRAFT_IMG_H - 0.5f) * GunH);
}

// how it lies on the ground: the end block is turned 90 degrees left
static float CraftGroundRot(int i) { return i == NUM_CRAFT_PARTS - 1 ? -pi / 2.0f : 0.0f; }

static vec2 CraftGroundFootprint(int i, float GunW, float GunH)
{
	const vec2 Size = CraftPartSize(i, GunW, GunH) * CRAFT_GROUND_SCALE;
	return CraftGroundRot(i) != 0.0f ? vec2(Size.y, Size.x) : Size;
}

static vec2 CraftPartOnGround(int i, float GunW, float GunH)
{
	// side by side on the ground, a little apart
	float Total = 0.0f;
	for(int k = 0; k < NUM_CRAFT_PARTS; k++)
		Total += CraftGroundFootprint(k, GunW, GunH).x + 10.0f;
	float x = s_CraftGround.x - Total / 2.0f;
	for(int k = 0; k < i; k++)
		x += CraftGroundFootprint(k, GunW, GunH).x + 10.0f;
	const vec2 Size = CraftGroundFootprint(i, GunW, GunH);
	return vec2(x + Size.x / 2.0f, s_CraftGround.y - Size.y / 2.0f);
}

static void CraftGunSize(float &GunW, float &GunH)
{
	GunW = g_pData->m_Weapons.m_aId[WEAPON_GRENADE].m_VisualSize;
	GunH = GunW * CRAFT_IMG_H / CRAFT_IMG_W;
}

static float CraftFlyStart(int i) { return CRAFT_GRAB + i * (CRAFT_FLY + CRAFT_HIT); }

// ---------- lost_rocket: laser mod (ring + two bars from the podium at 874, 336) ----------

static const vec2 s_ModGround = vec2(874 * 32.0f + 16.0f, 337 * 32.0f);
static constexpr float MOD_GROUND_SCALE = 1.0f; // same size as on the laser
static const ColorRGBA s_ModColor = ColorRGBA(1.0f, 0.0f, 0.43f, 1.0f);

// size of a part on the laser (ring: outer radius; bar: half width), the ground ones are MOD_GROUND_SCALE bigger
static vec2 ModPartHalfSize(int i) { return i == 0 ? vec2(6.0f, 6.0f) : vec2(7.0f, 1.5f); }
// where it sits on the laser, facing right (y down); drawn on the laser body itself: ring on the front part,
// the bars side by side on its lower half
static vec2 ModPartOnGun(int i, float GunW, float GunH)
{
	if(i == 0)
		return vec2(GunW * 0.3f, -GunH * 0.05f);
	return vec2(GunW * (i == 1 ? -0.1f : 0.12f), GunH * 0.18f);
}
static vec2 ModPartOnGround(int i)
{
	if(i == 0)
		return s_ModGround + vec2(-36.0f, -ModPartHalfSize(0).y * MOD_GROUND_SCALE);
	return s_ModGround + vec2(i == 1 ? 4.0f : 44.0f, -ModPartHalfSize(i).y * MOD_GROUND_SCALE);
}
static vec2 ModRotate(vec2 v, float a) { return vec2(v.x * std::cos(a) - v.y * std::sin(a), v.x * std::sin(a) + v.y * std::cos(a)); }
// a point on the laser in world space; facing left the laser is turned around and drawn mirrored
static vec2 ModGunToWorld(vec2 Local, vec2 WeaponPosition, float Rotation, bool Flip)
{
	return WeaponPosition + ModRotate(vec2(Local.x, Flip ? -Local.y : Local.y), Rotation);
}

void CPlayers::DrawModPart(int Part, vec2 Center, float Scale, float Rotation, float Alpha)
{
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(s_ModColor.r, s_ModColor.g, s_ModColor.b, Alpha);
	if(Part == 0)
	{
		// ring
		const float Outer = ModPartHalfSize(0).x * Scale, Inner = Outer * 0.68f;
		constexpr int SEGMENTS = 24;
		IGraphics::CFreeformItem aItems[SEGMENTS];
		for(int s = 0; s < SEGMENTS; s++)
		{
			const float a0 = s * 2.0f * pi / SEGMENTS, a1 = (s + 1) * 2.0f * pi / SEGMENTS;
			const vec2 o0 = Center + direction(a0) * Outer, o1 = Center + direction(a1) * Outer;
			const vec2 i0 = Center + direction(a0) * Inner, i1 = Center + direction(a1) * Inner;
			aItems[s] = IGraphics::CFreeformItem(o0.x, o0.y, o1.x, o1.y, i0.x, i0.y, i1.x, i1.y);
		}
		Graphics()->QuadsDrawFreeform(aItems, SEGMENTS);
	}
	else
	{
		// bar
		const vec2 H = ModPartHalfSize(Part) * Scale;
		const vec2 a = Center + ModRotate(vec2(-H.x, -H.y), Rotation), b = Center + ModRotate(vec2(H.x, -H.y), Rotation);
		const vec2 c = Center + ModRotate(vec2(-H.x, H.y), Rotation), d = Center + ModRotate(vec2(H.x, H.y), Rotation);
		IGraphics::CFreeformItem Item(a.x, a.y, b.x, b.y, c.x, c.y, d.x, d.y);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
	Graphics()->QuadsEnd();
}

float CPlayers::ModTime()
{
	if(m_ModStart < 0.0f)
		return -1.0f;
	const float T = Client()->LocalTime() - m_ModStart;
	if(T < ModTotal(ModWalk()))
		return T;
	m_ModStart = -1.0f;
	m_LaserModded = true;
	m_ModCarried = false;
	m_ModHoldStart = -1.0f;
	m_ModBlockedUntil = 0.0f;
	m_ModOverheated = false;
	Client()->Rcon("laser_mod 1");
	CCharacter::ms_LaserModCid = GameClient()->m_Snap.m_LocalClientId;
	return -1.0f;
}

// where the tee stands to take part i: the part right in front of it
static float ModStandX(int i) { return ModPartOnGround(i).x - 22.0f; }

float CPlayers::ModWalkShift(float RealX)
{
	const float T = ModTime();
	if(T < 0.0f || m_ModCarried)
		return 0.0f; // the tee has the parts in himself, no walking to the podium
	float X = RealX;
	for(int i = 0; i < NUM_MOD_PARTS; i++)
	{
		const float u = (T - ModPartStart(i, MOD_WALK)) / MOD_WALK;
		if(u < 0.0f)
			break;
		X = mix(X, ModStandX(i), CraftSmooth(u));
	}
	const float TEnd = ModPartStart(NUM_MOD_PARTS, MOD_WALK);
	if(T > TEnd)
		X = mix(X, RealX, CraftSmooth((T - TEnd) / MOD_WALK));
	return X - RealX;
}

void CPlayers::RenderModAssemble(const CTeeRenderInfo *pInfo, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha)
{
	const float T = ModTime();
	if(T < 0.0f)
		return;
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	const bool Flip = Direction.x < 0.0f;
	// the laser in front of the tee like for the craft
	const vec2 Front = Position + vec2(34.0f, 6.0f);
	const float Walk = ModWalk();
	const float TBack = ModTotal(Walk) - MOD_BACK;
	float Pose = CraftSmooth(T / MOD_GRAB);
	if(T > TBack)
		Pose = 1.0f - CraftSmooth((T - TBack) / MOD_BACK);
	const vec2 GunPos = mix(WeaponPosition, Front, Pose);
	const float GunRot = Rotation + CraftFrontTurn(Rotation) * Pose;
	const bool GunFlip = T > TBack ? Flip : (Flip && Pose < 0.5f);
	DrawCraftImage(GunPos, GunW, GunH, GunRot, GunFlip, nullptr, Alpha);

	// the parts: taken from the podium by the free hand, carried up and pressed on
	const vec2 Dir = vec2(1.0f, 0.0f);
	const vec2 Rest = GunPos + vec2(14.0f, 10.0f) - Dir;
	vec2 Hand = Rest;
	float HandAngle = -pi / 2.0f;
	for(int i = 0; i < NUM_MOD_PARTS; i++)
	{
		const float TPick = ModPartStart(i, Walk) + Walk;
		const vec2 Slot = ModGunToWorld(ModPartOnGun(i, GunW, GunH), GunPos, GunRot, GunFlip);
		if(T < ModPartStart(i, Walk))
			break;
		if(T < TPick)
		{
			// walking over: the hand comes back from the last part
			if(i > 0)
				Hand = mix(ModGunToWorld(ModPartOnGun(i - 1, GunW, GunH), GunPos, GunRot, GunFlip), Rest, CraftSmooth((T - ModPartStart(i, Walk)) / Walk));
			break;
		}
		const vec2 Ground = m_ModCarried ? Position + vec2(CraftTeeShift(), 0.0f) : ModPartOnGround(i); // carried: out of the tee itself
		const float Pick = (T - TPick) / MOD_PICK;
		if(Pick < 1.0f)
		{
			// reaches down to it, still lying on the podium
			Hand = mix(Rest, Ground + vec2(-4.0f, -6.0f), CraftSmooth(Pick));
			HandAngle = mix(-pi / 2.0f, -pi / 4.0f, CraftSmooth(Pick));
			break;
		}
		const float Fit = (T - TPick - MOD_PICK) / MOD_FIT;
		if(Fit >= 1.0f)
		{
			DrawModPart(i, Slot, 1.0f, GunRot, Alpha);
			Hand = Slot;
			continue;
		}
		// up to the laser in a small arc, shrinking to its size there, then pressed on with a click
		const float Carry = CraftSmooth(Fit / 0.7f);
		const float Press = CraftSmooth((Fit - 0.7f) / 0.3f);
		vec2 P = mix(Ground, Slot - vec2(0.0f, 9.0f), Carry);
		P.y -= 22.0f * 4.0f * Carry * (1.0f - Carry);
		P = mix(P, Slot, Press);
		DrawModPart(i, P, mix(m_ModCarried ? 0.0f : MOD_GROUND_SCALE, 1.0f, Carry), mix(0.0f, GunRot, Carry), Alpha);
		Hand = P + vec2(-4.0f, -6.0f) * (1.0f - Carry) + vec2(0.0f, -5.0f) * Carry;
		HandAngle = mix(-pi / 4.0f, -pi / 2.0f, Carry);
		if(m_ModClicks <= i && Fit >= 0.92f)
		{
			m_ModClicks = i + 1;
			GameClient()->m_Effects.PowerupShine(Slot, vec2(8.0f, 8.0f), Alpha);
			GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_WEAPON_SWITCH, 1.0f, Slot);
		}
		break;
	}
	if(T > ModPartStart(NUM_MOD_PARTS, Walk))
		Hand = mix(ModGunToWorld(ModPartOnGun(NUM_MOD_PARTS - 1, GunW, GunH), GunPos, GunRot, GunFlip), Rest, CraftSmooth((T - ModPartStart(NUM_MOD_PARTS, Walk)) / Walk));

	// hands: one holds the laser, the other works; back in the normal hold at the end
	if(T <= TBack)
	{
		RenderHand(pInfo, GunPos + vec2(-18.0f, 9.0f) - Dir, Dir, -pi / 2.0f, vec2(0.0f, 0.0f), Alpha);
		RenderHand(pInfo, Hand, Dir, HandAngle, vec2(0.0f, 0.0f), Alpha);
	}
	else
		RenderHand(pInfo, GunPos, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
}

void CPlayers::RenderLaserMod(vec2 WeaponPosition, float Rotation, bool Flip, float GunW, float GunH, float Alpha)
{
	const float Now = Client()->LocalTime();
	if(!m_LaserModded)
		return;

	// the parts sitting on the laser
	for(int i = 0; i < NUM_MOD_PARTS; i++)
		DrawModPart(i, ModGunToWorld(ModPartOnGun(i, GunW, GunH), WeaponPosition, Rotation, Flip), 1.0f, Rotation, Alpha);

	// heat, same rule as the server: hold fire up to 3 s, then 5 s overheated; let go early and it waits 1 s
	const bool Holding = GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy].m_Fire & 1;
	if(Now >= m_ModBlockedUntil)
	{
		m_ModOverheated = false;
		if(Holding)
		{
			if(m_ModHoldStart < 0.0f)
				m_ModHoldStart = Now;
			if(Now - m_ModHoldStart >= 3.0f)
			{
				m_ModBlockedUntil = Now + 5.0f;
				m_ModOverheated = true;
				m_ModHoldStart = -1.0f;
			}
		}
		else if(m_ModHoldStart >= 0.0f)
		{
			m_ModBlockedUntil = Now + 1.0f;
			m_ModHoldStart = -1.0f;
		}
	}
	if(m_ModHoldStart >= 0.0f && Now >= m_ModNextZap)
	{
		// working: the laser goes into the tee itself, a calm hum instead of the fast shot sound
		m_ModNextZap = Now + 0.5f;
		const vec2 Tee = GameClient()->m_LocalCharacterPos;
		GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_LASER_FIRE, 0.6f, Tee);
		GameClient()->m_Effects.PowerupShine(Tee, vec2(20.0f, 20.0f), Alpha);
	}
	if(m_ModHoldStart >= 0.0f)
		GameClient()->m_Effects.PowerupShine(GameClient()->m_LocalCharacterPos, vec2(14.0f, 14.0f), Alpha * 0.5f);
	CCharacter::ms_LaserModReady = Now >= m_ModBlockedUntil;
	if(m_ModHoldStart >= 0.0f)
	{
		// a small laser out of the front that bends back into the tee
		const vec2 Muzzle = ModGunToWorld(vec2(GunW * 0.48f, 0.0f), WeaponPosition, Rotation, Flip);
		const vec2 Out = ModGunToWorld(vec2(GunW * 0.48f + 22.0f, -6.0f), WeaponPosition, Rotation, Flip);
		const vec2 Tee = GameClient()->m_LocalCharacterPos;
		const float Flicker = 0.85f + 0.15f * std::sin(Now * 40.0f);
		auto Beam = [&](vec2 From, vec2 To, float Width, ColorRGBA Color) {
			const vec2 N = normalize(vec2(To.y - From.y, From.x - To.x)) * (Width / 2.0f);
			IGraphics::CFreeformItem Item(From.x - N.x, From.y - N.y, From.x + N.x, From.y + N.y, To.x - N.x, To.y - N.y, To.x + N.x, To.y + N.y);
			Graphics()->SetColor(Color.r, Color.g, Color.b, Color.a * Alpha);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		};
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		for(int Pass = 0; Pass < 2; Pass++)
		{
			const float W = (Pass == 0 ? 6.0f : 3.0f) * Flicker;
			const ColorRGBA C = Pass == 0 ? ColorRGBA(0.075f, 0.075f, 0.25f, 1.0f) : ColorRGBA(0.5f, 0.5f, 1.0f, 1.0f);
			Beam(Muzzle, Out, W, C);
			Beam(Out, Tee, W, C);
		}
		Graphics()->QuadsEnd();
	}
	// the whole laser turns red while it is held, fully red when it overheats; let go and it is normal again
	float Heat = m_ModHoldStart >= 0.0f ? std::min((Now - m_ModHoldStart) / 3.0f, 1.0f) : 0.0f;
	if(m_ModOverheated)
		Heat = 1.0f;
	if(Heat > 0.0f)
	{
		DrawCraftImage(WeaponPosition, GunW, GunH, Rotation, Flip, nullptr, Alpha * 0.8f * Heat, ColorRGBA(1.0f, 0.12f, 0.08f, 1.0f));
		for(int i = 0; i < NUM_MOD_PARTS; i++) // keep the parts on top
			DrawModPart(i, ModGunToWorld(ModPartOnGun(i, GunW, GunH), WeaponPosition, Rotation, Flip), 1.0f, Rotation, Alpha);
	}
	if(m_ModOverheated && Now >= m_ModNextSmoke)
	{
		// a little smoke out of the front
		m_ModNextSmoke = Now + 0.06f;
		const vec2 Muzzle = ModGunToWorld(vec2(GunW * 0.45f, -GunH * 0.2f), WeaponPosition, Rotation, Flip);
		GameClient()->m_Effects.SmokeTrail(Muzzle, vec2(random_float(-15.0f, 15.0f), -60.0f), Alpha * 0.8f, 0.06f);
	}
}

void CPlayers::RenderCraftGround()
{
	// the laser mod parts on the podium
	for(int i = 0; i < NUM_MOD_PARTS && !m_LaserModded && !m_ModCarried; i++)
	{
		if(m_ModStart >= 0.0f && Client()->LocalTime() - m_ModStart >= ModPartStart(i, MOD_WALK) + MOD_WALK + MOD_PICK)
			continue; // picked up
		DrawModPart(i, ModPartOnGround(i), MOD_GROUND_SCALE, 0.0f, 1.0f);
	}
	if(m_Crafted || m_CraftCarried || !m_CraftTexture.IsValid())
		return;
	const float T = CraftTime();
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	for(int i = 0; i < NUM_CRAFT_PARTS; i++)
	{
		if(T >= CraftFlyStart(i))
			continue; // picked up
		DrawCraftPart(i, CraftPartOnGround(i, GunW, GunH), CraftPartSize(i, GunW, GunH).x * CRAFT_GROUND_SCALE, CraftPartSize(i, GunW, GunH).y * CRAFT_GROUND_SCALE, CraftGroundRot(i), 1.0f);
	}
}

bool CPlayers::RenderCraftWeapon(const CTeeRenderInfo *pInfo, int Weapon, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha)
{
	if(!m_CraftTexture.IsValid())
		return false;
	const float T = CraftTime();
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	const bool Flip = Direction.x < 0.0f;
	if(T < 0.0f)
	{
		if(m_CraftShowWeapon >= 0 && (Weapon == m_CraftShowWeapon || Client()->LocalTime() > m_CraftShowUntil))
			m_CraftShowWeapon = -1; // the switch is there
		if(m_CraftShowWeapon == WEAPON_GRENADE && Weapon == WEAPON_LASER)
		{
			// taken apart, the switch to 4 is still on its way: already the old launcher in the normal hold
			Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[WEAPON_GRENADE]);
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
			Graphics()->QuadsSetRotation(Rotation);
			Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, WEAPON_GRENADE * 2 + (Flip ? 1 : 0), WeaponPosition.x, WeaponPosition.y);
			Graphics()->QuadsSetRotation(0.0f);
			RenderHand(pInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
			return true;
		}
		if(m_CraftShowWeapon == WEAPON_LASER && Weapon == WEAPON_GRENADE)
			Weapon = WEAPON_LASER; // built, the switch to 5 is still on its way: draw the new launcher already
		if(m_Crafted && m_ModStart >= 0.0f) // also while the switch to 5 is still on its way after a rebuild
		{
			RenderModAssemble(pInfo, Position, WeaponPosition, Direction, Rotation, Alpha);
			return true;
		}
		if(!m_Crafted || Weapon != WEAPON_LASER) // 4 is still the old grenade launcher
			return false;
		if(m_ModStart >= 0.0f)
		{
			RenderModAssemble(pInfo, Position, WeaponPosition, Direction, Rotation, Alpha);
			return true;
		}
		DrawCraftImage(WeaponPosition, GunW, GunH, Rotation, Flip, nullptr, Alpha);
		RenderLaserMod(WeaponPosition, Rotation, Flip, GunW, GunH, Alpha);
		RenderHand(pInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
		return true;
	}
	if(m_CraftReverse)
	{
		RenderCraftUndo(pInfo, T, Position, WeaponPosition, Direction, Rotation, Alpha);
		return true;
	}

	// the launcher in front of the tee, level, pointing right
	const vec2 Front = Position + vec2(34.0f, 6.0f);
	const float TBack = CRAFT_TOTAL - CRAFT_BACK;
	float Pose = CraftSmooth(T / CRAFT_GRAB);
	if(T > TBack)
		Pose = 1.0f - CraftSmooth((T - TBack) / CRAFT_BACK);
	const vec2 GunPos = mix(WeaponPosition, Front, Pose);
	const float GunRot = Rotation + CraftFrontTurn(Rotation) * Pose;
	const bool GunFlip = T > TBack ? Flip : (Flip && Pose < 0.5f);

	// old launcher, then the merge into the new one
	const float TMerge = CRAFT_GRAB + NUM_CRAFT_PARTS * (CRAFT_FLY + CRAFT_HIT);
	const float Merge = CraftSmooth((T - TMerge) / CRAFT_MERGE);
	if(Merge < 1.0f)
	{
		Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[WEAPON_GRENADE]);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->QuadsSetRotation(GunRot);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, WEAPON_GRENADE * 2 + (GunFlip ? 1 : 0), GunPos.x, GunPos.y);
		Graphics()->QuadsSetRotation(0.0f);
	}
	if(Merge > 0.0f)
		DrawCraftImage(GunPos, GunW, GunH, GunRot, GunFlip, nullptr, Alpha * Merge);
	if(Merge > 0.0f && Merge < 1.0f)
		GameClient()->m_Effects.PowerupShine(GunPos, vec2(GunW / 2.0f, GunH / 2.0f), Alpha);

	// the parts: in flight from the ground, then knocked on
	vec2 HammerPos = vec2(0.0f, 0.0f);
	float HammerRot = 0.0f;
	bool Hammering = false;
	for(int i = 0; i < NUM_CRAFT_PARTS && Merge < 1.0f; i++)
	{
		const float Start = CraftFlyStart(i);
		if(T < Start)
			break;
		const vec2 Size = CraftPartSize(i, GunW, GunH);
		const vec2 Slot = CraftPartOnGun(i, Front, GunW, GunH);
		const float Fly = CraftSmooth((T - Start) / CRAFT_FLY);
		if(Fly < 1.0f)
		{
			// lifted up from the ground in an arc, shrinking to its size on the launcher, spinning once.
			// once picked up the tee carries them: they come out of him and go back into him
			const vec2 From = m_CraftCarried ? Position : CraftPartOnGround(i, GunW, GunH);
			vec2 P = mix(From, Slot - vec2(0.0f, 10.0f), Fly);
			P.y -= (m_CraftCarried ? 30.0f : 70.0f) * 4.0f * Fly * (1.0f - Fly);
			const float Scale = mix(m_CraftCarried ? 0.0f : CRAFT_GROUND_SCALE, 1.0f, Fly);
			DrawCraftPart(i, P, Size.x * Scale, Size.y * Scale, (1.0f - Fly) * (2.0f * pi + (m_CraftCarried ? 0.0f : CraftGroundRot(i))), Alpha);
			continue;
		}
		// sits on the launcher, the hammer comes down on it
		const float Hit = (T - Start - CRAFT_FLY) / CRAFT_HIT;
		const float Down = Hit < 0.55f ? CraftSmooth(Hit / 0.55f) : (Hit < 0.75f ? 1.0f : 1.0f - CraftSmooth((Hit - 0.75f) / 0.25f));
		const float Settle = std::min(Hit / 0.55f, 1.0f);
		DrawCraftPart(i, Slot - vec2(0.0f, 10.0f * (1.0f - Settle * Settle)), Size.x, Size.y, 0.0f, Alpha);
		if(Hit < 1.0f)
		{
			Hammering = true;
			HammerPos = Slot + mix(vec2(-14.0f, -42.0f), vec2(-4.0f, -20.0f), Down);
			HammerRot = -pi / 2.0f + mix(-1.1f, 0.35f, Down);
			if(m_CraftHits <= i && Hit >= 0.55f)
			{
				m_CraftHits = i + 1;
				GameClient()->m_Effects.HammerHit(Slot, Alpha, 1.0f);
			}
		}
	}

	// hands: both on the launcher, the front one takes the hammer while it knocks
	const vec2 Dir = vec2(1.0f, 0.0f);
	if(Pose > 0.0f && T <= TBack)
		RenderHand(pInfo, GunPos + vec2(-18.0f, 9.0f) - Dir, Dir, -pi / 2.0f, vec2(0.0f, 0.0f), Alpha);
	else
		RenderHand(pInfo, GunPos, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
	if(Hammering)
	{
		Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[WEAPON_HAMMER]);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->QuadsSetRotation(HammerRot);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, WEAPON_HAMMER * 2, HammerPos.x, HammerPos.y);
		Graphics()->QuadsSetRotation(0.0f);
		RenderHand(pInfo, HammerPos + vec2(-6.0f, 14.0f) - Dir, Dir, -pi / 4.0f, vec2(0.0f, 0.0f), Alpha);
	}
	else if(Pose > 0.0f && T <= TBack)
		RenderHand(pInfo, GunPos + vec2(14.0f, 10.0f) - Dir, Dir, -pi / 2.0f, vec2(0.0f, 0.0f), Alpha);
	return true;
}

void CPlayers::RenderCraftUndo(const CTeeRenderInfo *pInfo, float T, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha)
{
	float GunW, GunH;
	CraftGunSize(GunW, GunH);
	const bool Flip = Direction.x < 0.0f;
	const vec2 Front = Position + vec2(34.0f, 6.0f);
	const float Extra = UndoExtra();
	const float TSplit = UNDO_GRAB + Extra, TTwirl = UndoPullStart(NUM_CRAFT_PARTS, Extra), TBack = UNDO_TOTAL + Extra - UNDO_BACK;
	float Pose = CraftSmooth(T / UNDO_GRAB);
	if(T > TBack)
		Pose = 1.0f - CraftSmooth((T - TBack) / UNDO_BACK);
	vec2 GunPos = mix(WeaponPosition, Front, Pose);
	float GunRot = Rotation + CraftFrontTurn(Rotation) * Pose;
	const bool GunFlip = T > TBack ? Flip : (Flip && Pose < 0.5f);
	float aStart[MAX_UNDO_PULLS], aReach[MAX_UNDO_PULLS];
	const int NumPulls = UndoPulls(aStart, aReach);
	const int NumMod = m_UndoMod ? NUM_MOD_PARTS : 0;

	// shakes harder and harder in the hands, then the flash splits it into the old launcher with the parts loose on it
	const float Split = (T - TSplit) / UNDO_SPLIT;
	if(Split >= 0.0f && Split < 0.6f)
		GunPos += vec2(std::sin(T * 90.0f), std::cos(T * 70.0f)) * 2.5f * (Split / 0.6f);
	const float Apart = CraftSmooth((Split - 0.6f) / 0.25f);
	const vec2 Hold = GunPos; // the hands stay here while the launcher is tossed
	if(T > TTwirl && T <= TBack)
	{
		const float w = (T - TTwirl) / UNDO_TWIRL;
		GunPos.y -= 22.0f * std::sin(pi * w);
		GunRot -= 2.0f * pi * CraftSmooth(w);
	}
	if(Apart < 1.0f)
		DrawCraftImage(GunPos, GunW, GunH, GunRot, GunFlip, nullptr, Alpha * (1.0f - Apart));
	if(Apart > 0.0f)
	{
		Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[WEAPON_GRENADE]);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha * Apart);
		Graphics()->QuadsSetRotation(GunRot);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, WEAPON_GRENADE * 2 + (GunFlip ? 1 : 0), GunPos.x, GunPos.y);
		Graphics()->QuadsSetRotation(0.0f);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	}
	if(Apart > 0.0f && Apart < 1.0f)
		GameClient()->m_Effects.PowerupShine(GunPos, vec2(GunW / 2.0f, GunH / 2.0f), Alpha);

	// the parts: first the ring and the bars of the mod (if it has them), then the launcher parts loose on it from the
	// end block back; each one is pulled off and tossed into the tee
	const vec2 Dir = vec2(1.0f, 0.0f);
	const vec2 Rest = Hold + vec2(14.0f, 10.0f) - Dir;
	vec2 Hand = Rest;
	float HandAngle = -pi / 2.0f;
	for(int j = 0; j < NumPulls; j++)
	{
		const bool Mod = j < NumMod;
		const int i = Mod ? j : NUM_CRAFT_PARTS - 1 - (j - NumMod);
		if(!Mod && Apart <= 0.0f)
			continue; // still one piece
		const vec2 Size = Mod ? vec2(0.0f, 0.0f) : CraftPartSize(i, GunW, GunH);
		const vec2 Slot = Mod ? ModGunToWorld(ModPartOnGun(i, GunW, GunH), GunPos, GunRot, GunFlip) : CraftPartOnGun(i, GunPos, GunW, GunH) - vec2(0.0f, 2.0f * Apart); // sits up a little, loose
		auto Draw = [&](vec2 P, float Rot, float Scale, float A) {
			if(Mod)
				DrawModPart(i, P, Scale, GunRot + Rot, A);
			else
				DrawCraftPart(i, P, Size.x * Scale, Size.y * Scale, Rot, A);
		};
		const float u = (T - aStart[j]) / UNDO_PULL;
		const int k = j;
		if(u >= 1.0f)
			continue; // gone into the tee
		if(u < 0.3f)
		{
			// still on it, the hand reaches over
			Draw(Slot, 0.0f, 1.0f, Mod ? Alpha : Alpha * Apart);
			if(u >= 0.0f)
			{
				Hand = mix(Rest, Slot + vec2(-4.0f, -6.0f), CraftSmooth(u / 0.3f));
				HandAngle = mix(-pi / 2.0f, -pi / 3.0f, CraftSmooth(u / 0.3f));
			}
			continue;
		}
		vec2 P = Slot;
		float Rot = 0.0f, Scale = 1.0f;
		if(u < 0.5f)
		{
			// wiggled loose
			P.x += std::sin(u * 120.0f) * 2.0f;
			Rot = std::sin(u * 95.0f) * 0.15f;
		}
		else if(u < 0.65f)
		{
			// yanked off up and back
			const float y = CraftSmooth((u - 0.5f) / 0.15f);
			P += vec2(-10.0f, -24.0f) * y;
			Rot = -0.6f * y;
			if(m_CraftHits <= k)
			{
				m_CraftHits = k + 1;
				GameClient()->m_Effects.PowerupShine(Slot, vec2(10.0f, 10.0f), Alpha);
				GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_WEAPON_SWITCH, 1.0f, Slot);
			}
		}
		else
		{
			// tossed over in an arc into the tee, shrinking away, the hand goes back
			const float f = CraftSmooth((u - 0.65f) / 0.35f);
			const vec2 From = Slot + vec2(-10.0f, -24.0f);
			P = mix(From, Position, f);
			P.y -= 26.0f * 4.0f * f * (1.0f - f);
			Rot = -0.6f - 2.0f * pi * f;
			Scale = 1.0f - f;
			Hand = mix(From + vec2(-4.0f, -6.0f), Rest, f);
		}
		if(u < 0.65f)
		{
			Hand = P + vec2(-4.0f, -6.0f);
			HandAngle = -pi / 3.0f;
		}
		Draw(P, Rot, Scale, Alpha);
	}

	// hands: both on it (they let it go up and catch it again on the twirl), the normal hold at the end
	if(Pose > 0.0f && T <= TBack)
	{
		RenderHand(pInfo, Hold + vec2(-18.0f, 9.0f) - Dir, Dir, -pi / 2.0f, vec2(0.0f, 0.0f), Alpha);
		RenderHand(pInfo, Hand, Dir, HandAngle, vec2(0.0f, 0.0f), Alpha);
	}
	else
		RenderHand(pInfo, GunPos, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha);
}

// ---------- lost_rocket: the lever at 426 63 ----------

// lever_base.png (281x127): dome and plank, lever_handle.png (218x45): the handle lying right, pivot at its left middle
static constexpr float LEVER_IMG_W = 281.0f, LEVER_IMG_H = 127.0f, LEVER_HANDLE_W = 218.0f, LEVER_HANDLE_H = 45.0f;
static constexpr float LEVER_SCALE = 64.0f / LEVER_IMG_W; // 2 tiles wide
static const vec2 s_LeverPos = vec2(426 * 32.0f, 64 * 32.0f); // left end of the plank, on the floor
static const vec2 s_LeverPivot = s_LeverPos + vec2(128.6f, 104.0f - LEVER_IMG_H) * LEVER_SCALE;
static constexpr float LEVER_REST = -0.545f, LEVER_MID = -pi / 2.0f, LEVER_END = -pi - LEVER_REST; // up right, straight up, up left
static constexpr float LEVER_GRIP = 41.0f; // the hand on the grip, from the pivot
static constexpr float LEVER_STAND = 34.0f; // the tee stands this far left of the grip
static constexpr float LEVER_WALK = 0.45f, LEVER_PULL1 = 0.6f, LEVER_HOLD = 0.3f, LEVER_PULL2 = 0.35f, LEVER_SETTLE = 0.25f;
static constexpr float LEVER_TOTAL = LEVER_WALK + LEVER_PULL1 + LEVER_HOLD + LEVER_PULL2 + LEVER_SETTLE + LEVER_WALK;

static vec2 LeverGrip(float Angle)
{
	return s_LeverPivot + vec2(std::cos(Angle), std::sin(Angle)) * LEVER_GRIP;
}

float CPlayers::LeverTime()
{
	if(m_LeverStart < 0.0f)
		return -1.0f;
	const float T = Client()->LocalTime() - m_LeverStart;
	if(T >= LEVER_TOTAL)
	{
		m_LeverStart = -1.0f;
		m_LeverPulled = !m_LeverBack;
		return -1.0f;
	}
	// grabs it, the lever clicks over at the end
	if(m_LeverSounds == 0 && T >= LEVER_WALK)
	{
		m_LeverSounds = 1;
		GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_HOOK_ATTACH_GROUND, 1.0f, LeverGrip(LEVER_REST));
	}
	if(m_LeverSounds == 1 && T >= LEVER_WALK + LEVER_PULL1 + LEVER_HOLD + LEVER_PULL2)
	{
		m_LeverSounds = 2;
		GameClient()->m_Sounds.PlayAt(CSounds::CHN_WORLD, SOUND_WEAPON_SWITCH, 1.0f, s_LeverPivot);	}
	return T;
}

static float LeverPullAngle(float T);
float CPlayers::LeverAngle(float T) const
{
	if(T < 0.0f)
		return m_LeverPulled ? LEVER_END : LEVER_REST;
	// back over to the right: the same moves, mirrored
	return m_LeverBack ? -pi - LeverPullAngle(T) : LeverPullAngle(T);
}

static float LeverPullAngle(float T)
{
	float u = T - LEVER_WALK;
	if(u < 0.0f)
		return LEVER_REST;
	if(u < LEVER_PULL1)
	{
		// half way, slowly against the stiff lever with a little shake
		const float p = u / LEVER_PULL1;
		return mix(LEVER_REST, LEVER_MID, CraftSmooth(p)) + 0.035f * std::sin(p * pi * 7.0f) * (1.0f - p);
	}
	u -= LEVER_PULL1;
	if(u < LEVER_HOLD)
		return LEVER_MID - 0.02f * std::sin(u / LEVER_HOLD * pi * 3.0f); // stuck for a moment
	u -= LEVER_HOLD;
	if(u < LEVER_PULL2)
	{
		const float p = u / LEVER_PULL2;
		return mix(LEVER_MID, LEVER_END, p * p); // then it gives way, all the way over
	}
	u -= LEVER_PULL2;
	const float p = std::min(u / LEVER_SETTLE, 1.0f);
	return LEVER_END - 0.12f * std::sin(pi * p) * (1.0f - p); // bounces at the stop
}

float CPlayers::LeverWalkShift(float RealX)
{
	const float T = LeverTime();
	if(T < 0.0f)
		return 0.0f;
	const float Pull = LeverGrip(LeverAngle(T)).x - LEVER_STAND;
	const float From = LeverGrip(m_LeverBack ? LEVER_END : LEVER_REST).x - LEVER_STAND, To = LeverGrip(m_LeverBack ? LEVER_REST : LEVER_END).x - LEVER_STAND;
	if(T < LEVER_WALK)
		return (mix(RealX, From, CraftSmooth(T / LEVER_WALK)) - RealX);
	if(T > LEVER_TOTAL - LEVER_WALK)
		return (mix(To, RealX, CraftSmooth((T - (LEVER_TOTAL - LEVER_WALK)) / LEVER_WALK)) - RealX);
	return Pull - RealX;
}

void CPlayers::RenderLever()
{
	if(!m_LeverBaseTexture.IsValid() || !m_LeverHandleTexture.IsValid())
		return;
	// the handle under the dome, turning around the pivot
	const float Angle = LeverAngle(LeverTime());
	const float Len = LEVER_HANDLE_W * LEVER_SCALE;
	const vec2 Center = s_LeverPivot + vec2(std::cos(Angle), std::sin(Angle)) * (Len / 2.0f);
	Graphics()->WrapClamp(); // no line from the other edge of the image
	Graphics()->TextureSet(m_LeverHandleTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	Graphics()->QuadsSetRotation(Angle);
	IGraphics::CQuadItem Handle(Center.x, Center.y, Len, LEVER_HANDLE_H * LEVER_SCALE);
	Graphics()->QuadsDraw(&Handle, 1);
	Graphics()->QuadsEnd();
	Graphics()->QuadsSetRotation(0.0f);

	Graphics()->TextureSet(m_LeverBaseTexture);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	IGraphics::CQuadItem Base(s_LeverPos.x + 32.0f, s_LeverPos.y - LEVER_IMG_H * LEVER_SCALE / 2.0f, 64.0f, LEVER_IMG_H * LEVER_SCALE);
	Graphics()->QuadsDraw(&Base, 1);
	Graphics()->QuadsEnd();
	Graphics()->WrapNormal();
}

void CPlayers::RenderLeverHand(const CTeeRenderInfo *pInfo, vec2 TeePosition, float Alpha)
{
	const float T = LeverTime();
	if(T < 0.0f)
		return;
	// reaches out at the end of the walk, holds the grip, lets go and takes the hand back
	const vec2 Rest = TeePosition + vec2(14.0f, 6.0f);
	const float TLet = LEVER_TOTAL - LEVER_WALK;
	float Hold = CraftSmooth((T - LEVER_WALK * 0.5f) / (LEVER_WALK * 0.5f));
	if(T > TLet - 0.1f)
		Hold = 1.0f - CraftSmooth((T - (TLet - 0.1f)) / 0.25f);
	if(Hold <= 0.0f)
		return;
	const vec2 Hand = mix(Rest, LeverGrip(LeverAngle(T)), Hold);
	RenderHand(pInfo, Hand, vec2(1.0f, 0.0f), mix(-pi / 2.0f, -pi / 4.0f, Hold), vec2(0.0f, 0.0f), Alpha);
}

void CPlayers::CraftFeet(CAnimState *pState, float WalkTime)
{
	// the feet (back one left, front one right) brace, step and tap along with the craft and the laser mod
	CAnimKeyframe *pBack = const_cast<CAnimKeyframe *>(pState->GetBackFoot());
	CAnimKeyframe *pFront = const_cast<CAnimKeyframe *>(pState->GetFrontFoot());
	auto Brace = [&](float p) {
		pBack->m_X -= 4.0f * p;
		pFront->m_X += 3.0f * p;
	};
	auto Step = [&](float u, bool Right) {
		// one step: the leading foot lifts and goes first, the other one follows
		u = std::clamp(u, 0.0f, 1.0f);
		CAnimKeyframe *pLead = Right ? pFront : pBack, *pTrail = Right ? pBack : pFront;
		CAnimKeyframe *pFoot = u < 0.5f ? pLead : pTrail;
		const float s = Right ? 1.0f : -1.0f, a = std::sin(pi * std::fmod(u * 2.0f, 1.0f));
		pFoot->m_Y -= 5.0f * a;
		pFoot->m_X += 3.0f * s * a;
		pFoot->m_Angle -= 0.04f * s * a;
	};
	auto Tap = [&](float a) {
		// front foot lifts its toe and stamps down
		pFront->m_Y -= 3.0f * a;
		pFront->m_Angle -= 0.05f * a;
	};

	const float Tl = LeverTime();
	if(Tl >= 0.0f)
	{
		const float Walk = LeverWalkShift(GameClient()->m_LocalCharacterPos.x);
		if((Tl < LEVER_WALK || Tl > LEVER_TOTAL - LEVER_WALK) && std::abs(Walk) > 3.0f)
		{
			// walking up to the lever, and back to where it stood
			pState->Set(&g_pData->m_aAnimations[ANIM_BASE], 0.0f);
			pState->Add(&g_pData->m_aAnimations[ANIM_WALK], WalkTime, 1.0f);
			return;
		}
		// leans back while pulling, harder on the first half
		const float P1 = (Tl - LEVER_WALK) / LEVER_PULL1, P2 = (Tl - LEVER_WALK - LEVER_PULL1 - LEVER_HOLD) / LEVER_PULL2;
		float Pose = CraftSmooth((Tl - LEVER_WALK + 0.1f) / 0.2f);
		if(Tl > LEVER_TOTAL - LEVER_WALK - 0.15f)
			Pose = 1.0f - CraftSmooth((Tl - (LEVER_TOTAL - LEVER_WALK - 0.15f)) / 0.15f);
		Brace(Pose);
		if(P1 >= 0.0f && P1 < 1.0f)
		{
			pFront->m_Y -= 3.0f * std::sin(pi * P1);
			pFront->m_Angle -= 0.06f * std::sin(pi * P1);
		}
		if(P2 >= 0.0f && P2 < 1.0f)
			Step(P2, m_LeverBack); // steps back with it, or forward when pushing it back
		return;
	}

	const float Tm = ModTime();
	if(Tm >= 0.0f)
	{
		const float Walk = ModWalk(), ModBack = ModTotal(Walk) - MOD_BACK;
		for(int i = 0; i <= NUM_MOD_PARTS; i++)
		{
			const float u = (Tm - ModPartStart(i, Walk)) / Walk;
			if(u >= 0.0f && u < 1.0f && !m_ModCarried)
			{
				// walking over with the laser in the hands
				pState->Set(&g_pData->m_aAnimations[ANIM_BASE], 0.0f);
				pState->Add(&g_pData->m_aAnimations[ANIM_WALK], WalkTime, 1.0f);
				return;
			}
		}
		float Pose = CraftSmooth(Tm / MOD_GRAB);
		if(Tm > ModBack)
			Pose = 1.0f - CraftSmooth((Tm - ModBack) / MOD_BACK);
		Brace(Pose);
		if(m_ModShiftFrom > 2.0f)
			Step((Tm - MOD_GRAB) / (Walk + MOD_PICK), false); // right after the rebuild: steps back from the end of the laser
		for(int i = 0; i < NUM_MOD_PARTS; i++)
		{
			const float Pick = (Tm - ModPartStart(i, Walk) - Walk) / MOD_PICK;
			if(Pick >= 0.0f && Pick < 1.0f)
				pFront->m_X += 3.0f * std::sin(pi * Pick); // steps in to reach down
			const float Fit = (Tm - ModPartStart(i, Walk) - Walk - MOD_PICK) / MOD_FIT;
			if(Fit >= 0.7f && Fit < 1.0f)
				Tap(std::sin(pi * (Fit - 0.7f) / 0.3f));
		}
		return;
	}

	const float T = CraftTime();
	if(T < 0.0f)
		return;
	if(m_CraftReverse)
	{
		const float TBack = UNDO_TOTAL + UndoExtra() - UNDO_BACK, TTwirl = UndoPullStart(NUM_CRAFT_PARTS, UndoExtra());
		float Pose = CraftSmooth(T / UNDO_GRAB);
		if(T > TBack)
			Pose = 1.0f - CraftSmooth((T - TBack) / UNDO_BACK);
		Brace(Pose);
		float aStart[MAX_UNDO_PULLS], aReach[MAX_UNDO_PULLS];
		const int NumPulls = UndoPulls(aStart, aReach);
		float Prev = 0.0f;
		for(int j = 0; j < NumPulls; j++)
		{
			const float Reach = aReach[j];
			const float u = (T - aStart[j]) / UNDO_PULL;
			if(u >= 0.0f && u < 0.3f && std::abs(Reach - Prev) > 2.0f)
				Step(u / 0.3f, Reach > Prev);
			if(u >= 0.0f && u < 1.0f)
			{
				// leans back on the yank: front toe up, back foot pushes in
				const float y = UndoYank(u);
				pFront->m_Y -= 3.0f * y;
				pFront->m_Angle -= 0.06f * y;
				pBack->m_X -= 2.0f * y;
			}
			Prev = Reach;
		}
		if(T > TTwirl && T <= TBack && Prev > 2.0f)
			Step((T - TTwirl) / UNDO_TWIRL, false);
		return;
	}
	const float TBack = CRAFT_TOTAL - CRAFT_BACK;
	float Pose = CraftSmooth(T / CRAFT_GRAB);
	if(T > TBack)
		Pose = 1.0f - CraftSmooth((T - TBack) / CRAFT_BACK);
	Brace(Pose);
	float Prev = 0.0f;
	for(int i = 0; i < NUM_CRAFT_PARTS; i++)
	{
		const float u = (T - CraftFlyStart(i)) / CRAFT_FLY;
		if(u >= 0.0f && u < 1.0f && std::abs(CraftReach(i) - Prev) > 2.0f)
			Step(u, CraftReach(i) > Prev);
		const float Hit = (T - CraftFlyStart(i) - CRAFT_FLY) / CRAFT_HIT;
		if(Hit >= 0.0f && Hit < 1.0f)
			Tap(std::sin(pi * std::min(Hit / 0.55f, 1.0f))); // stamps with the hammer
		Prev = CraftReach(i);
	}
	if(T > TBack)
		Step((T - TBack) / CRAFT_BACK, false);
}

void CPlayers::ConCraft(IConsole::IResult *pResult, void *pUserData)
{
	CPlayers *pSelf = (CPlayers *)pUserData;
	if(pSelf->m_CraftStart >= 0.0f || pSelf->m_ModStart >= 0.0f || pSelf->m_LeverStart >= 0.0f)
		return; // still running
	// next to the lever (4 blocks to the left, 2 to the right): pulls it over, or pushes it back
	const vec2 ToLever = pSelf->GameClient()->m_LocalCharacterPos - s_LeverPivot;
	if(pSelf->GameClient()->m_Snap.m_pLocalCharacter && ToLever.x > -4 * 32.0f && ToLever.x < 2 * 32.0f && std::abs(ToLever.y) < 2 * 32.0f)
	{
		pSelf->m_LeverBack = pSelf->m_LeverPulled;
		pSelf->m_LeverStart = pSelf->Client()->LocalTime();
		pSelf->m_LeverSounds = 0;
		return;
	}
	// next to the podium (1 block around it) with the new laser in hand: the ring and the bars go onto it
	const CNetObj_Character *pLocal = pSelf->GameClient()->m_Snap.m_pLocalCharacter;
	const vec2 ToPodium = pSelf->GameClient()->m_LocalCharacterPos - s_ModGround;
	if(pLocal && std::abs(ToPodium.x) <= 5 * 32.0f && ToPodium.y > -4 * 32.0f && ToPodium.y < 1 * 32.0f)
	{
		if(pSelf->m_Crafted && !pSelf->m_LaserModded && pLocal->m_Weapon == WEAPON_LASER)
		{
			pSelf->m_ModStart = pSelf->Client()->LocalTime();
			pSelf->m_ModClicks = 0;
			pSelf->m_ModShiftFrom = 0.0f;
			return;
		}
		if(!pSelf->m_LaserModded && !(pSelf->m_ModCarried && !pSelf->m_Crafted)) // rebuilding from the tee works here too
			return;
	}
	// taking a modded laser apart: the tee pulls the ring and the bars off into himself first, the laser stops working
	pSelf->m_UndoMod = pSelf->m_LaserModded && pSelf->m_Crafted;
	if(pSelf->m_LaserModded)
	{
		pSelf->m_LaserModded = false;
		pSelf->m_ModCarried = true;
		pSelf->Client()->Rcon("laser_mod 0"), CCharacter::ms_LaserModCid = -1;
	}
	// E builds it, E again takes it apart: the parts go back to the ground and it is the grenade launcher again
	pSelf->m_CraftReverse = pSelf->m_Crafted;
	pSelf->m_CraftSwitched = false;
	pSelf->m_CraftHits = 0;
	pSelf->m_Crafted = false;
	pSelf->m_CraftStart = pSelf->Client()->LocalTime();
}

void CPlayers::ConCraftReset(IConsole::IResult *pResult, void *pUserData)
{
	CPlayers *pSelf = (CPlayers *)pUserData;
	if(pSelf->m_Crafted)
	{
		pSelf->Client()->Rcon("grenade");
		pSelf->Client()->Rcon("unlaser");
		pSelf->GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = WEAPON_GRENADE + 1;
	}
	if(pSelf->m_LaserModded || pSelf->m_ModStart >= 0.0f)
		pSelf->Client()->Rcon("laser_mod 0"), CCharacter::ms_LaserModCid = -1;
	pSelf->m_LaserModded = false;
	pSelf->m_ModCarried = false; // mod parts back on the podium
	pSelf->m_UndoMod = false;
	pSelf->m_ModStart = -1.0f;
	pSelf->m_Crafted = false;
	pSelf->m_CraftCarried = false; // parts back on the ground
	pSelf->m_CraftHits = 0;
	pSelf->m_CraftStart = -1.0f;
	pSelf->m_LeverPulled = false; // lever back up
	pSelf->m_LeverStart = -1.0f;
}

void CPlayers::OnConsoleInit()
{
	Console()->Register("craft", "", CFGFLAG_CLIENT, ConCraft, this, "lost_rocket: take the parts from the ground and build the new grenade launcher");
	Console()->Register("craft_reset", "", CFGFLAG_CLIENT, ConCraftReset, this, "lost_rocket: old grenade launcher, parts back on the ground");
}
