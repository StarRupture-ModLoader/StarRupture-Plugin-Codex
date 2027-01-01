#pragma once

#include "plugin_interface.h"
#include "UI/pin_refusal.h"

#include <string>

// The Codex search box (opened via a configurable keybind, closed with Esc)
// and the recipe detail window it opens into.
namespace CodexUI
{
	void Init(IPluginSelf* self);

	// Once per engine tick: puts the saved pins back as soon as the recipe list is ready.
	void Tick();

	// Pins the recipe that makes the item, as a right-click on it in a Codex
	// window does. `name` is the item's shown name. Any thread: the pin is made on
	// the next rendered frame.
	void PinProductOf(const std::string& uniqueItemName, const std::string& name);

	// Why a pin click on this item would make no pin right now, or None when it
	// would pin. Judged by the click's own rule on the last published pin set.
	// Game thread.
	CodexPinRefusal::Reason PinClickRefusal(const std::string& uniqueItemName);

	// A pin click that cannot make a pin: logs it and, unless the reason is a
	// log-only one, shows a short note by the cursor. Any thread.
	void RefusePin(CodexPinRefusal::Reason reason, const std::string& name);

	// Before any key is unbound at shutdown: stops config changes being applied.
	void StopConfigUpdates(IPluginSelf* self);
	void Shutdown(IPluginSelf* self);
}
