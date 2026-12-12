// TexStudio: this part is not in the public source (the author's own tools); only empty functions so it builds.
#include "editor.h"
#include "mapitems/layer_front.h"
#include "mapitems/layer_speedup.h"
#include "mapitems/layer_switch.h"
#include "mapitems/layer_tele.h"
#include "mapitems/layer_tune.h"
#include "texstudio_speed_plan.h"
#include <base/io.h>
#include <base/str.h>
#include <base/time.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <game/mapitems.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
void CEditor::GenerateSpeedParts()
{
}
void CEditor::RenderSpeedProgress()
{
}
void CEditor::UpdateSpeedParts()
{
}
CUi::EPopupMenuFunctionResult CEditor::PopupSpeedParts(void *pContext, CUIRect View, bool Active)
{
	return {};
}
void CEditor::OpenSpeedParts(float X, float Y)
{
}
void CEditor::RunSpeedParts(const char *pArgs)
{
}
