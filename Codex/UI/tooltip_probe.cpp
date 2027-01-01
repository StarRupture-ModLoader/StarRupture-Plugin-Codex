#include "tooltip_probe.h"

#ifdef CODEX_DEV_BUILD

#include "tooltip_watch.h"
#include "Plugin Core/Helpers/plugin_helpers.h"
#include "Plugin Core/codex_fields.h"

#include <cmath>
#include <cstdio>
#include <set>
#include <string>

namespace CodexTooltipProbe
{
	namespace
	{
		constexpr int kTooltips = 40;
		constexpr int kMaxDepth = 24;

		struct Size
		{
			double x = -1.0;
			double y = -1.0;

			bool Differs(const Size& other) const { return std::fabs(x - other.x) > 0.5 || std::fabs(y - other.y) > 0.5; }
		};

		struct Measured
		{
			Size tooltipDesired, tooltipReal, promptDesired, promptReal;

			bool Differs(const Measured& other) const
			{
				return tooltipDesired.Differs(other.tooltipDesired) || tooltipReal.Differs(other.tooltipReal)
					|| promptDesired.Differs(other.promptDesired) || promptReal.Differs(other.promptReal);
			}
		};

		int g_count = 0;
		bool g_settling = false;
		Measured g_first;
		std::set<std::string> g_missing;
		std::set<std::string> g_classes;

		void Missing(const std::string& what)
		{
			if (g_missing.insert(what).second)
				LOG_INFO("TooltipProbe: %s was not found; that value is skipped.", what.c_str());
		}

		// The SDK's wrappers call what they look up without checking it, so look
		// first.
		bool Has(SDK::UClass* cls, const char* className, const char* function)
		{
			if (cls && cls->GetFunction(className, function))
				return true;
			Missing(std::string(className) + "." + function);
			return false;
		}

		bool HasSlate(const char* function)
		{
			return Has(SDK::USlateBlueprintLibrary::StaticClass(), "SlateBlueprintLibrary", function);
		}

		Size DesiredSize(SDK::UWidget* widget)
		{
			if (!Has(widget->Class, "Widget", "GetDesiredSize"))
				return {};
			const SDK::FVector2D size = widget->GetDesiredSize();
			return { size.X, size.Y };
		}

		Size RealSize(SDK::UWidget* widget)
		{
			if (!Has(widget->Class, "Widget", "GetCachedGeometry") || !HasSlate("GetLocalSize"))
				return {};
			const SDK::FVector2D size = SDK::USlateBlueprintLibrary::GetLocalSize(widget->GetCachedGeometry());
			return { size.X, size.Y };
		}

		// The prompt's top left corner, measured from the tooltip's.
		Size Position(SDK::UWidget* prompt, SDK::UWidget* tooltip)
		{
			if (!Has(prompt->Class, "Widget", "GetCachedGeometry") || !HasSlate("LocalToAbsolute") || !HasSlate("AbsoluteToLocal"))
				return {};
			const SDK::FVector2D corner = SDK::USlateBlueprintLibrary::LocalToAbsolute(prompt->GetCachedGeometry(), SDK::FVector2D{ 0.0, 0.0 });
			const SDK::FVector2D at = SDK::USlateBlueprintLibrary::AbsoluteToLocal(tooltip->GetCachedGeometry(), corner);
			return { at.X, at.Y };
		}

		std::string ClassName(const SDK::UObject* object)
		{
			return object && object->Class ? object->Class->GetName() : std::string("none");
		}

		SDK::UWidget* Parent(SDK::UWidget* widget)
		{
			return Has(widget->Class, "Widget", "GetParent") ? widget->GetParent() : nullptr;
		}

		std::string Text(const Size& size)
		{
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%.0fx%.0f", size.x, size.y);
			return buffer;
		}

		std::string Point(const Size& at)
		{
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "(%.0f,%.0f)", at.x, at.y);
			return buffer;
		}

		// A size box's height limits, where the widget has them and they are on.
		std::string HeightLimits(const IPluginObjectProperties* properties, SDK::UWidget* widget)
		{
			std::string limits;
			for (const char* name : { "HeightOverride", "MinDesiredHeight", "MaxDesiredHeight" })
			{
				const PluginPropertyHandle flag = properties->FindPropertyOnObject(widget, (std::string("bOverride_") + name).c_str());
				const PluginPropertyHandle value = properties->FindPropertyOnObject(widget, name);
				bool on = false;
				double height = 0.0;
				if (flag && value && properties->GetBoolProperty(widget, flag, &on) && on
					&& properties->GetFloatProperty(widget, value, &height))
					limits += " " + std::string(name) + "=" + std::to_string(static_cast<int>(height));
			}
			return limits;
		}

		// What holds the prompt, out to the root of the tooltip.
		void LogAncestors(const IPluginObjectProperties* properties, SDK::UUserWidget* tooltip, SDK::UWidget* prompt)
		{
			if (!g_classes.insert(ClassName(tooltip)).second)
				return;

			SDK::UWidget* widget = prompt;
			for (int depth = 0; widget && depth < kMaxDepth; ++depth)
			{
				SDK::UPanelSlot** slot = CodexFields::WidgetSlot.In(properties, widget);
				if (!slot)
					Missing("Widget.Slot");
				LOG_INFO("TooltipProbe: chain of %s, %d: class=%s slot=%s%s", ClassName(tooltip).c_str(), depth,
					ClassName(widget).c_str(), ClassName(slot ? *slot : nullptr).c_str(), HeightLimits(properties, widget).c_str());
				widget = Parent(widget);
			}
		}

		void Log(const CodexTooltipWatch::Report& report, const char* why)
		{
			IPluginHooks* hooks = GetHooks();
			const IPluginObjectProperties* properties = hooks ? hooks->ObjectProperties : nullptr;
			if (!properties)
			{
				Missing("the loader's property reader");
				return;
			}
			if (report.item.empty())
				Missing("the tooltip's item name");

			SDK::UUserWidget* tooltip = report.tooltip;
			Measured now;
			now.tooltipDesired = DesiredSize(tooltip);
			now.tooltipReal = RealSize(tooltip);

			std::string about = "prompt=none";
			SDK::UUserWidget** found = CodexFields::TooltipPrompt.In(properties, tooltip);
			SDK::UUserWidget* prompt = found ? *found : nullptr;
			if (!found)
				Missing("TooltipPrompt");
			if (prompt)
			{
				now.promptDesired = DesiredSize(prompt);
				now.promptReal = RealSize(prompt);
				const int visibility = Has(prompt->Class, "Widget", "GetVisibility") ? static_cast<int>(prompt->GetVisibility()) : -1;
				about = "prompt parent=" + ClassName(Parent(prompt)) + " visibility=" + std::to_string(visibility)
					+ " desired=" + Text(now.promptDesired) + " real=" + Text(now.promptReal)
					+ " at=" + Point(Position(prompt, tooltip));
			}

			const bool second = !why;
			if (second && !now.Differs(g_first))
				return;

			LOG_INFO("TooltipProbe: %s index=%d seen=%s item='%s' tooltip desired=%s real=%s %s",
				second ? "settled" : why, report.index, report.seenBefore ? "yes" : "no", report.item.c_str(),
				Text(now.tooltipDesired).c_str(), Text(now.tooltipReal).c_str(), about.c_str());
			g_first = now;
			if (prompt)
				LogAncestors(properties, tooltip, prompt);
		}

		void OnTooltip(const CodexTooltipWatch::Report& report)
		{
			using CodexTooltipWatch::Event;

			switch (report.event)
			{
			case Event::Appeared:
			case Event::ItemChanged:
				if (g_count >= kTooltips)
					break;
				++g_count;
				g_settling = true;
				Log(report, report.event == Event::Appeared ? "appeared" : "item changed");
				return;
			case Event::Stayed:
				if (g_settling)
					Log(report, nullptr);
				g_settling = false;
				break;
			case Event::Gone:
				g_settling = false;
				break;
			}

			if (g_count >= kTooltips && !g_settling)
			{
				LOG_INFO("TooltipProbe: %d tooltips logged, stopping.", g_count);
				CodexTooltipWatch::SetConsumer(nullptr);
			}
		}
	}

	void Start()
	{
		g_count = 0;
		g_settling = false;
		g_missing.clear();
		g_classes.clear();
		CodexTooltipWatch::SetConsumer(&OnTooltip);
	}
}

#endif
