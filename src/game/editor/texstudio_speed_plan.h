/* TexStudio: speed parts (voids like the Celeste room: freeze + no-gravity zone + speedup) - the tee's physics and
   the generator, independent of the editor */
#ifndef GAME_EDITOR_TEXSTUDIO_SPEED_PLAN_H
#define GAME_EDITOR_TEXSTUDIO_SPEED_PLAN_H

#include <base/vmath.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct SSpeedTune
{
	float m_Gravity = 0.5f;
	float m_GroundControlSpeed = 10.0f, m_GroundControlAccel = 2.0f, m_GroundFriction = 0.5f, m_GroundJumpImpulse = 13.2f;
	float m_AirJumpImpulse = 12.0f, m_AirControlSpeed = 5.0f, m_AirControlAccel = 1.5f, m_AirFriction = 0.95f;
	float m_GroundElasticityX = 0.0f, m_GroundElasticityY = 0.0f;
	float m_VelrampStart = 550.0f, m_VelrampRange = 2000.0f, m_VelrampCurvature = 1.4f;
};

struct SSpeedWorld
{
	int m_X0 = 0, m_Y0 = 0, m_W = 0, m_H = 0;
	std::vector<uint8_t> m_vSolid; // hook / unhook blocks
	std::vector<uint8_t> m_vGame, m_vGameFlags, m_vFront, m_vFrontFlags;
	std::vector<uint8_t> m_vKill; // death tiles and red tele tiles (back to the checkpoint)
	std::vector<uint8_t> m_vZone; // tune zone number
	std::vector<uint8_t> m_vSwType, m_vSwDelay;
	std::vector<uint8_t> m_vSpForce, m_vSpMax;
	std::vector<int16_t> m_vSpAngle;
	SSpeedTune m_aTune[256];
	void Init(int X0, int Y0, int W, int H);
	bool In(int x, int y) const { return x >= m_X0 && y >= m_Y0 && x < m_X0 + m_W && y < m_Y0 + m_H; }
	int Idx(int x, int y) const { return (y - m_Y0) * m_W + x - m_X0; }
};

struct SSpeedOptions
{
	int m_Slack = 2; // every jump may come this many ticks early or late
	int m_States = 12; // tee states every new piece is checked with
	int m_MaxLoose = 2; // orbs / bounce pads in a row, then a void must come (voids bring the states together)
	bool m_SideVoids = true, m_UpVoids = true, m_Pads = true, m_Orbs = true;
	int m_Deco = 60; // spiky islands around the way
	int m_Corridor = 15; // how far from the drawn way the pieces may be (tiles)
	int m_Jumps = 1; // the tee's jumps (1: like the Celeste room after its jump switch)
	int m_TimeLimit = 300; // seconds
	int m_VoidZone = 3, m_PadZone = 2, m_SwitchNumber = 100, m_FreezeDelay = 3, m_KillNumber = 1;
	std::vector<int> m_vUpSizes{4, 5, 9, 12, 14};
	int m_Checks = 100; // random timing runs at the end
};

enum
{
	SPEED_HR = 0, // void pushing right (4x3)
	SPEED_HL, // void pushing left
	SPEED_UV, // up void (3 x N)
	SPEED_ORB, // refill orb (2x2)
	SPEED_PAD, // bounce pad (2x2 block under a 4x2 zone)
	SPEED_END, // landing ledge at the end of the way
	NUM_SPEED_KINDS
};

struct SSpeedPiece
{
	int m_Kind, m_X, m_Y, m_N; // top-left cell (pad: its zone's top-left; end: ledge left end, m_N = width)
	int m_D, m_J, m_R; // the move that reaches it: hold direction D (released after tick R), jump at tick J (-1: none)
};

struct SSpeedResult
{
	bool m_Ok = false;
	std::string m_Status;
	std::vector<SSpeedPiece> m_vPieces;
	std::vector<ivec2> m_vSolid; // new unhook blocks (islands, ledges, pad blocks)
	std::vector<ivec2> m_vKill; // new red tiles (island tops)
	std::vector<vec2> m_vRun; // the planned run (world units)
	ivec2 m_Start{0, 0};
	int m_Ticks = 0;
	int m_aChecksOk[3] = {0, 0, 0}; // random timing runs that finish, with jumps moved up to 0 / 1 / 2 ticks
	int m_Checks = 0;
};

bool SpeedPlan(const SSpeedWorld &World, const std::vector<ivec2> &vWay, const SSpeedOptions &Opt, int Seed, SSpeedResult &Result, std::atomic<int> *pProgress, std::atomic<bool> *pCancel);


#endif
