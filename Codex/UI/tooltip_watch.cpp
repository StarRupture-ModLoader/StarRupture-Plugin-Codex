#include "tooltip_watch.h"
#include "game_tooltip_pin.h"

#include "Chimera_classes.hpp"
#include "object_ref.h"

#include <algorithm>
#include <vector>

namespace CodexTooltipWatch
{
	namespace
	{
		constexpr float kWalkSeconds = 0.25f;
		constexpr size_t kRemembered = 64;

		Consumer g_consumer = nullptr;
		float g_sinceWalk = 0.0f;
		// Only compared, never called: a closed tooltip must not be touched.
		ObjectRef<SDK::UUserWidget> g_current;
		int32_t g_index = -1;
		std::string g_item;
		std::vector<ObjectRef<SDK::UUserWidget>> g_seen;

		void Lose()
		{
			if (g_index < 0)
				return;
			const Report report{ Event::Gone, nullptr, g_index, true, g_item };
			g_current.Reset();
			g_index = -1;
			g_item.clear();
			if (g_consumer)
				g_consumer(report);
		}

		void Walk()
		{
			const std::vector<SDK::UUserWidget*> shown = CodexTooltipPin::ShownTooltips();
			if (shown.empty())
			{
				Lose();
				return;
			}

			SDK::UUserWidget* tooltip = shown.front();
			const ObjectRef<SDK::UUserWidget> ref(tooltip);
			std::string item = CodexTooltipPin::TooltipItem(tooltip);
			Event event = Event::Stayed;
			bool seenBefore = true;
			if (g_index < 0 || ref != g_current)
			{
				Lose();
				event = Event::Appeared;
				seenBefore = std::find(g_seen.begin(), g_seen.end(), ref) != g_seen.end();
				if (!seenBefore)
				{
					if (g_seen.size() >= kRemembered)
						g_seen.erase(g_seen.begin());
					g_seen.push_back(ref);
				}
			}
			else if (item != g_item)
				event = Event::ItemChanged;

			g_current = ref;
			g_index = tooltip->Index;
			g_item = item;
			if (g_consumer)
				g_consumer({ event, tooltip, g_index, seenBefore, item });
		}
	}

	void SetConsumer(Consumer consumer)
	{
		g_consumer = consumer;
		if (consumer)
			return;
		g_current.Reset();
		g_index = -1;
		g_item.clear();
		g_seen.clear();
		g_sinceWalk = 0.0f;
	}

	void Tick(float deltaSeconds, bool cursorUp)
	{
		if (!g_consumer)
			return;
		if (!cursorUp)
		{
			Lose();
			g_sinceWalk = kWalkSeconds; // walk on the first tick the cursor is back
			return;
		}
		g_sinceWalk += deltaSeconds;
		if (g_sinceWalk < kWalkSeconds)
			return;
		g_sinceWalk = 0.0f;
		Walk();
	}
}
