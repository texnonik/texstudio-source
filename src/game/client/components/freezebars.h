#ifndef GAME_CLIENT_COMPONENTS_FREEZEBARS_H
#define GAME_CLIENT_COMPONENTS_FREEZEBARS_H
#include <base/color.h>

#include <game/client/component.h>

class CFreezeBars : public CComponent
{
	void RenderFreezeBar(int ClientId);
	void RenderGrenadeTimer(int ClientId);
	void RenderFreezeBarPos(float x, float y, float Width, float Height, float Progress, float Alpha = 1.0f);
	bool IsPlayerInfoAvailable(int ClientId) const;

public:
	// 1 right after the own grenade is fired, 0 when it explodes or there is none
	float GrenadeTimerProgress(int ClientId);
	ColorRGBA GrenadeTimerColor(float Progress);

	int Sizeof() const override { return sizeof(*this); }
	void OnRender() override;
};

#endif
