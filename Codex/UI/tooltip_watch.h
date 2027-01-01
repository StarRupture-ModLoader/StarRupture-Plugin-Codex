#pragma once

#include <cstdint>
#include <string>

namespace SDK
{
	class UUserWidget;
}

// Follows the game's open item tooltip and tells one consumer about it. Walks the
// widgets at most four times a second, only while the cursor is up, and not at
// all without a consumer. Game thread only.
namespace CodexTooltipWatch
{
	enum class Event
	{
		Appeared,    // a tooltip is on screen that was not at the last walk
		ItemChanged, // the same tooltip shows another item
		Stayed,      // the same tooltip and item, once per later walk
		Gone         // the followed tooltip is no longer on screen
	};

	struct Report
	{
		Event event;
		// From this walk, good for this call only. Null for Gone.
		SDK::UUserWidget* tooltip;
		int32_t index;     // the tooltip's object index
		bool seenBefore;   // Appeared: this object was followed before
		std::string item;  // the header's item name, empty when unreadable
	};

	using Consumer = void (*)(const Report&);

	// Null stops the watcher.
	void SetConsumer(Consumer consumer);
	void Tick(float deltaSeconds, bool cursorUp);
}
