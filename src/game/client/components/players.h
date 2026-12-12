/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_PLAYERS_H
#define GAME_CLIENT_COMPONENTS_PLAYERS_H
#include <generated/protocol.h>

#include <engine/console.h>
#include <engine/graphics.h>

#include <game/client/component.h>
#include <game/client/render.h>

class CPlayers : public CComponent
{
	friend class CGhost;
	friend class CWatchServers; // TexStudio: players of other servers

	void RenderHand6(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);
	void RenderHand7(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);

	void RenderHand(const CTeeRenderInfo *pInfo, vec2 CenterPos, vec2 Dir, float AngleOffset, vec2 PostRotOffset, float Alpha);
	void RenderPlayer(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.f);
	void RenderHook(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.f);
	void RenderHookCollLine(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		int ClientId);
	bool IsPlayerInfoAvailable(int ClientId) const;

	int m_WeaponEmoteQuadContainerIndex;
	int m_aWeaponSpriteMuzzleQuadContainerIndex[NUM_WEAPONS];

	void CreateNinjaTeeRenderInfo();
	void CreateSpectatorTeeRenderInfo();

	std::shared_ptr<CManagedTeeRenderInfo> m_pNinjaTeeRenderInfo;
	std::shared_ptr<CManagedTeeRenderInfo> m_pSpectatorTeeRenderInfo;

	// lost_rocket: the tee builds the new grenade launcher from parts lying on the ground (console: craft, craft_reset)
	IGraphics::CTextureHandle m_CraftTexture;
	IGraphics::CTextureHandle m_CraftPartsTexture;
	float m_CraftStart = -1.0f; // local time the animation started, -1 = not running
	int m_CraftHits = 0;
	bool m_Crafted = false;
	bool m_CraftReverse = false; // taking it apart again
	bool m_CraftSwitched = false;
	int m_CraftShowWeapon = -1; // switched to this one, drawn like it until the switch has arrived
	float m_CraftShowUntil = 0.0f;
	bool m_CraftCarried = false; // the parts were picked up from the ground, the tee carries them now
	void LoadCraftTexture();
	IGraphics::CTextureHandle LoadCraftPng(const char *pPath);
	float CraftTime();
	float CraftTeeShift();
	void RenderCraftGround();
	void DrawCraftImage(vec2 Center, float Width, float Height, float Rotation, bool Flip, const float *pRect, float Alpha, ColorRGBA Color = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
	// laser mod: ring and two bars from the podium go onto the laser (E next to the podium while holding it)
	bool m_LaserModded = false;
	float m_ModStart = -1.0f;
	float m_ModHoldStart = -1.0f; // same timing as the server (CCharacter::LaserModTick), for the heat look
	float m_ModBlockedUntil = 0.0f;
	bool m_ModOverheated = false;
	float m_ModNextSmoke = 0.0f;
	float m_ModNextZap = 0.0f;
	int m_ModClicks = 0;
	bool m_UndoMod = false; // taking it apart starts with the mod parts
	bool m_ModCarried = false; // the mod parts went into the tee, the podium is empty
	float m_ModShiftFrom = 0.0f; // the mod right after a rebuild: the tee steps back from here
	float ModWalk() const;
	float UndoExtra() const;
	int UndoPulls(float *pStart, float *pReach) const;
	float ModTime();
	float ModWalkShift(float RealX);
	void RenderModAssemble(const CTeeRenderInfo *pInfo, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha);
	void RenderCraftUndo(const CTeeRenderInfo *pInfo, float T, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha);
	void CraftFeet(class CAnimState *pState, float WalkTime);
	void DrawModPart(int Part, vec2 Center, float Scale, float Rotation, float Alpha);
	void RenderLaserMod(vec2 WeaponPosition, float Rotation, bool Flip, float GunW, float GunH, float Alpha);
	void DrawCraftPart(int Part, vec2 Center, float Width, float Height, float Rotation, float Alpha);
	bool RenderCraftWeapon(const CTeeRenderInfo *pInfo, int Weapon, vec2 Position, vec2 WeaponPosition, vec2 Direction, float Rotation, float Alpha);
	// lever at 426 63: E next to it, the tee grabs the handle and pulls it over to the left, half way first
	IGraphics::CTextureHandle m_LeverBaseTexture;
	IGraphics::CTextureHandle m_LeverHandleTexture;
	float m_LeverStart = -1.0f;
	bool m_LeverPulled = false;
	bool m_LeverBack = false; // pushing it back over to the right
	int m_LeverSounds = 0;
	float LeverTime();
	float LeverAngle(float T) const;
	float LeverWalkShift(float RealX);
	void RenderLever();
	void RenderLeverHand(const CTeeRenderInfo *pInfo, vec2 TeePosition, float Alpha);
	static void ConCraft(IConsole::IResult *pResult, void *pUserData);
	static void ConCraftReset(IConsole::IResult *pResult, void *pUserData);

public:
	float GetPlayerTargetAngle(
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		int ClientId,
		float Intra = 0.0f);

	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnConsoleInit() override;
	void OnRender() override;

	const std::shared_ptr<CManagedTeeRenderInfo> &NinjaTeeRenderInfo() const { return m_pNinjaTeeRenderInfo; }
	const std::shared_ptr<CManagedTeeRenderInfo> &SpectatorTeeRenderInfo() const { return m_pSpectatorTeeRenderInfo; }
};

#endif
