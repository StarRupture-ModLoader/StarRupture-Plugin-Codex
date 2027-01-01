#pragma once

#include "plugin_interface.h"
#include "UI/pin_layout.h"
#include "UI/tooltip_lines.h"

#include <string>
#include <vector>

namespace SDK
{
	class UUserWidget;
}

// Pinning from the game's own menus (recipe station, company delivery panel,
// machine menus). While the game's item tooltip is open, the pin key
// (right-click by default, set in the config) pins the recipe that makes the
// item the tooltip shows, the same pin a right-click on that item gives in a
// Codex window. Ctrl+right-click (GamePlannerKey) opens the item in the
// production planner, the same page the Planner button opens.
namespace CodexTooltipPin
{
	void Init(IPluginSelf* self);
	// Binds GamePinKey or GamePlannerKey again after its setting changed.
	void RebindKey(const char* key, const char* combo);

	// The loader's UI state bits Codex follows: the pause menu, and a game screen
	// having the mouse cursor up (a machine menu, the recipe station, the inventory).
	inline constexpr uint64_t kPauseMenuBit = PLUGIN_UI_PAUSE_MENU;
	inline constexpr uint64_t kCursorUpBit = PLUGIN_UI_CURSOR_UP;
	inline constexpr uint64_t kUIStateMask = kPauseMenuBit | kCursorUpBit;

	// True while the Escape menu is up or a game screen has the game cursor up
	// (a machine menu, the recipe station, the inventory, the build menu). It is
	// one input of CodexPinLayout::PinsInteractive, which decides when the pinned
	// cards' controls and the pin layer arrow show.
	inline bool PinLayerMenuUp(uint64_t state)
	{
		return CodexPinLayout::PinLayerMenuUp((state & kPauseMenuBit) != 0, (state & kCursorUpBit) != 0);
	}

	// The loader's UI state as of its last game tick. Only the bits in
	// kUIStateMask are kept current. Safe from any thread.
	uint64_t UIState();
	void Tick(float deltaSeconds);

	// The item tooltips on screen, from the engine's widget search. Game thread
	// only, and the pointers are good for this tick only.
	std::vector<SDK::UUserWidget*> ShownTooltips();
	// The item name in the header of a tooltip ShownTooltips gave this tick, or
	// empty when it cannot be read. Game thread only.
	std::string TooltipItem(SDK::UUserWidget* tooltip);
	// The lines the open item tooltip gets: what a pin click and the planner
	// click would do on it right now. Empty with no tooltip or no such action.
	// Walks the widgets. Game thread only.
	CodexTooltipLines::Lines ShownLines();
	void Shutdown(IPluginSelf* self);
}
