#include "game_tooltip_pin.h"
#include "codex_ui.h"
#include "Icons/codex_icons.h"
#include "Recipes/codex_recipes.h"
#include "Planner/codex_planner.h"
#include "Plugin Core/Helpers/plugin_helpers.h"
#include "Plugin Core/Config/plugin_config.h"
#include "Plugin Core/codex_fields.h"
#include "UI/key_binding.h"
#include "UI/tooltip_watch.h"
#include "UI/tooltip_probe.h"

#include "ChimeraUI_classes.hpp"
#include "object_ref.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace CodexTooltipPin
{
	namespace
	{
		bool EqualsNoCase(const std::string& a, const std::string& b)
		{
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
				[](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
		}

		void AddOnce(std::vector<std::string>& names, const std::string& name)
		{
			if (std::find(names.begin(), names.end(), name) == names.end())
				names.push_back(name);
		}

		// The item name in the tooltip's header, or empty.
		std::string TooltipTitle(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip)
		{
			SDK::UUserWidget** header = CodexFields::TooltipInfoWidget.In(properties, tooltip);
			if (!header || !*header)
				return {};
			SDK::UTextBlock** name = CodexFields::TooltipItemName.In(properties, *header);
			if (!name || !*name || !(*name)->IsA(SDK::UTextBlock::StaticClass()))
				return {};
			const SDK::FText text = (*name)->GetText();
			return SDK::UKismetTextLibrary::Conv_TextToString(text).ToString();
		}

		// The image id of the texture the tooltip's icon shows, or 0. Read in the
		// tick that looks at the tooltip; the texture is not kept.
		uint32_t TooltipImage(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip)
		{
			SDK::UImage** icon = CodexFields::TooltipIcon.In(properties, tooltip);
			if (!icon || !*icon)
				return 0;
			const SDK::FSlateBrush* brush = CodexFields::ImageBrush.In(properties, *icon);
			return brush ? CodexIcons::ImageOfTexture(brush->ResourceObject) : 0;
		}

		// The item the tooltip shows, among the items a recipe makes: by its
		// title, and by its icon where the title is unreadable or names more than
		// one item. A title naming no product (a raw resource) gives nothing, so
		// an icon it shares with a product cannot pin that product. Empty when
		// that leaves anything but exactly one, with `why` set to the reason. The
		// icons are compared by image id, 0 meaning unknown.
		std::string MatchProduct(const std::string& title, uint32_t image, CodexPinRefusal::Reason& why)
		{
			std::vector<std::string> byName;
			std::vector<std::string> byIcon;
			const auto catalogue = CodexRecipes::GetCatalogue();
			if (!catalogue)
			{
				why = CodexPinRefusal::Reason::NotLoaded;
				return std::string();
			}
			for (const CodexRecipes::RecipeInfo& recipe : catalogue->recipes)
			{
				const std::string& item = recipe.output.uniqueItemName;
				if (item.empty())
					continue;
				if (!title.empty() && EqualsNoCase(recipe.output.displayName, title))
					AddOnce(byName, item);
				if (CodexIcons::SameImage(recipe.output.itemImage, image))
					AddOnce(byIcon, item);
			}

			if (byName.size() == 1)
				return byName.front();

			std::vector<std::string> both;
			for (const std::string& item : byName)
				if (std::find(byIcon.begin(), byIcon.end(), item) != byIcon.end())
					both.push_back(item);

			const std::vector<std::string>& picked = title.empty() ? byIcon : both;
			if (picked.size() == 1)
				return picked.front();

			if (byName.size() > 1 || (title.empty() && byIcon.size() > 1))
				why = CodexPinRefusal::Reason::Ambiguous;
			else if (title.empty())
				why = CodexPinRefusal::Reason::Unreadable;
			else
				why = CodexPinRefusal::Reason::NoRecipe;
			return std::string();
		}


		// What one look at the screen found. The pointers are good for the tick
		// that made it and no longer.
		struct Observation
		{
			std::vector<SDK::UUserWidget*> all;   // every item tooltip the engine lists as alive
			std::vector<SDK::UUserWidget*> shown; // those on screen
		};

		// Every widget of a class (or below it) that the engine's own widget search
		// lists. That search leaves out objects the garbage collector has marked
		// unreachable, and the engine asserts, fatally, on a call to one (ProcessEvent
		// "marked unreachable"). A closed tooltip is exactly that: nothing holds it
		// once its popup is gone. So no widget is called through a pointer that did
		// not come out of this function in the same tick, and what is remembered
		// across ticks is only an ObjectRef, compared and never called.
		std::vector<SDK::UUserWidget*> LiveWidgets(SDK::UClass* widgetClass)
		{
			std::vector<SDK::UUserWidget*> live;
			SDK::UWorld* world = PluginSdkRuntime::GetWorld();
			if (!world || !widgetClass)
				return live;

			constexpr uint32_t kDeadFlags =
				static_cast<uint32_t>(SDK::EObjectFlags::BeginDestroyed) |
				static_cast<uint32_t>(SDK::EObjectFlags::FinishDestroyed) |
				static_cast<uint32_t>(SDK::EObjectFlags::MirroredGarbage);

			SDK::TArray<SDK::UUserWidget*> found;
			SDK::UWidgetBlueprintLibrary::GetAllWidgetsOfClass(world, &found, widgetClass, false);
			SDK::UUserWidget* const* data = found.GetDataPtr();
			for (int i = 0; i < found.Num(); ++i)
				if (data[i] && !(static_cast<uint32_t>(data[i]->Flags) & kDeadFlags))
					live.push_back(data[i]);

			// The engine allocated the array's buffer and the SDK's TArray does not
			// free it; this runs four times a second, so give it back.
			IPluginHooks* hooks = GetHooks();
			if (found.GetDataPtr() && hooks && hooks->Memory && hooks->Memory->Free)
				hooks->Memory->Free(const_cast<SDK::UUserWidget**>(found.GetDataPtr()));
			return live;
		}

		bool Lists(const std::vector<SDK::UUserWidget*>& live, const ObjectRef<SDK::UUserWidget>& ref)
		{
			return std::any_of(live.begin(), live.end(), [&](SDK::UUserWidget* w) { return ObjectRef<SDK::UUserWidget>(w) == ref; });
		}

		// The item tooltips alive now, and which of them are on screen (the Slate
		// widget of a tooltip whose popup closed is gone, and IsVisible is false).
		Observation Observe()
		{
			Observation seen;
			seen.all = LiveWidgets(SDK::UCr_UW_InventoryToolTip::StaticClass());
			for (SDK::UUserWidget* tooltip : seen.all)
				if (tooltip->IsVisible())
					seen.shown.push_back(tooltip);
			return seen;
		}

		// The class of the inventory slot whose tooltip is open, or empty when
		// none is. Right-click is the game's own action on an inventory slot, and
		// the Codex's pin stays off those tooltips; a recipe list or a
		// machine's crafting entries are not slots of these classes. Only the open
		// popup counts, so this reads the slots' own TooltipAnchor, not the screen.
		std::string OpenInventorySlot(IPluginObjectProperties* properties)
		{
			for (SDK::UClass* slotClass : { SDK::UCrUW_InventorySlot::StaticClass(), SDK::UCrUW_WeaponSlot::StaticClass() })
			{
				for (SDK::UUserWidget* slot : LiveWidgets(slotClass))
				{
					SDK::UMenuAnchor** anchor = CodexFields::SlotTooltipAnchor.In(properties, slot);
					if (anchor && *anchor && (*anchor)->IsOpen())
						return slot->Class ? slot->Class->GetName() : std::string("inventory slot");
				}
			}
			return {};
		}

		// What the pin or the planner key would act on: the product's unique name
		// and the name the tooltip shows for it. With a tooltip up that gives no
		// product, `item` is empty and `refused` says why.
		struct Target
		{
			std::string item;
			std::string title;
			CodexPinRefusal::Reason refused = CodexPinRefusal::Reason::None;
		};

		// The item to act on given what is open. With no tooltip open there is
		// nothing to act on and nothing refused.
		Target PinTarget(IPluginObjectProperties* properties, const Observation& seen)
		{
			using CodexPinRefusal::Reason;

			if (seen.shown.empty())
			{
				LOG_DEBUG("CodexTooltipPin: no item tooltip is open.");
				return {};
			}
			if (!properties)
				return { {}, {}, Reason::Unreadable };

			if (!OpenInventorySlot(properties).empty())
				return { {}, TooltipTitle(properties, seen.shown.front()), Reason::InventorySlot };
			if (!CodexRecipes::IsReady())
				return { {}, TooltipTitle(properties, seen.shown.front()), Reason::NotLoaded };

			Target found;
			Target refused;
			for (SDK::UUserWidget* tooltip : seen.shown)
			{
				const std::string title = TooltipTitle(properties, tooltip);
				Reason why = Reason::None;
				const std::string item = MatchProduct(title, TooltipImage(properties, tooltip), why);
				if (item.empty())
				{
					refused = { {}, title, why };
					continue;
				}
				if (!found.item.empty() && found.item != item)
					return { {}, {}, Reason::SeveralTooltips };
				found = { item, title };
			}
			return found.item.empty() ? refused : found;
		}

		std::atomic<uint64_t> g_uiState{ 0 }; // the loader's UI state, for the render thread

		// Game thread, from the loader's tick, when a bit Codex follows changes.
		void OnUIStateChanged(uint64_t /*oldState*/, uint64_t newState, void* /*userData*/)
		{
			g_uiState.store(newState, std::memory_order_relaxed);
		}

		// Runs from the game's window messages, on the game thread and before
		// the game handles the click, which may close the tooltip. So the item
		// is read here, and only its names are handed on.
		Target ReadTarget()
		{
			bool tooltipUp = false;
			try
			{
				const Observation seen = Observe();
				tooltipUp = !seen.shown.empty();
				IPluginHooks* hooks = GetHooks();
				return PinTarget(hooks ? hooks->ObjectProperties : nullptr, seen);
			}
			catch (...)
			{
				LOG_WARN("CodexTooltipPin: reading the open tooltip failed.");
				return { {}, {}, tooltipUp ? CodexPinRefusal::Reason::Unreadable : CodexPinRefusal::Reason::None };
			}
		}

		// The key that opens the planner, when set; a pin key without modifiers
		// also fires while another key is held, so the pin steps aside for it.
		bool PlannerKeyHeld()
		{
			IPluginHooks* hooks = GetHooks();
			const std::string key = CodexConfig::Config::GetGamePlannerKey();
			return !key.empty() && hooks && hooks->Input && hooks->Input->IsKeyHeld && hooks->Input->IsKeyHeld(key.c_str());
		}

		void OnPinKeyPressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed || PlannerKeyHeld())
				return;

			const Target target = ReadTarget();
			if (target.refused != CodexPinRefusal::Reason::None)
			{
				// A closed tooltip can stay listed as visible, so a note needs the
				// cursor up. Without the GameMenu hook that is not known.
				IPluginHooks* hooks = GetHooks();
				if (hooks && hooks->GameMenu && !(g_uiState.load(std::memory_order_relaxed) & kCursorUpBit))
				{
					LOG_DEBUG("CodexTooltipPin: no pin note for '%s', the cursor is not up.",
						CodexPinRefusal::ItemName(target.title).c_str());
					return;
				}
				CodexUI::RefusePin(target.refused, target.title);
				return;
			}
			if (target.item.empty())
				return;

			LOG_INFO("CodexTooltipPin: pin asked for '%s' from the game's tooltip.", target.item.c_str());
			CodexUI::PinProductOf(target.item, target.title);
		}

		// The item the planner key was asked to open; the browser is started from
		// the tick, not from inside the window message. A keybind callback and the
		// tick may not share a thread, so the string is behind a mutex.
		std::mutex  g_plannerAskLock;
		std::string g_plannerAskItem;

		std::string TakePlannerAsk()
		{
			std::lock_guard<std::mutex> lock(g_plannerAskLock);
			std::string item;
			item.swap(g_plannerAskItem);
			return item;
		}

		void OnPlannerKeyPressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed)
				return;

			const Target target = ReadTarget();
			if (target.item.empty())
			{
				if (target.refused != CodexPinRefusal::Reason::None)
					LOG_INFO("CodexTooltipPin: planner not opened for '%s': %s.",
						CodexPinRefusal::ItemName(target.title).c_str(), CodexPinRefusal::LogReason(target.refused));
				return;
			}

			LOG_INFO("CodexTooltipPin: planner asked for '%s' from the game's tooltip.", target.item.c_str());
			std::lock_guard<std::mutex> lock(g_plannerAskLock);
			g_plannerAskItem = target.item;
		}

		// The recipe the planner click takes an item's display name from; null
		// when none makes it, and then the click opens nothing.
		const CodexRecipes::RecipeInfo* Producing(const CodexRecipes::Catalogue& catalogue, const std::string& item)
		{
			for (const CodexRecipes::RecipeInfo& recipe : catalogue.recipes)
				if (recipe.output.uniqueItemName == item)
					return &recipe;
			return nullptr;
		}

		KeyBinding g_pinKeyBinding{ &OnPinKeyPressed };
		KeyBinding g_plannerKeyBinding{ &OnPlannerKeyPressed };
		// Between Init and Shutdown, the only time a changed key is bound.
		bool g_keysLive = false;
	}

	uint64_t UIState()
	{
		return g_uiState.load(std::memory_order_relaxed);
	}

	std::vector<SDK::UUserWidget*> ShownTooltips()
	{
		return Observe().shown;
	}

	std::string TooltipItem(SDK::UUserWidget* tooltip)
	{
		IPluginHooks* hooks = GetHooks();
		IPluginObjectProperties* properties = hooks ? hooks->ObjectProperties : nullptr;
		return properties ? TooltipTitle(properties, tooltip) : std::string();
	}

	CodexTooltipLines::Lines ShownLines()
	{
		if (!CodexFields::RecipeCodex.On())
			return {};

		CodexTooltipLines::Answers answers;
		const Target target = ReadTarget();
		if (!target.item.empty())
		{
			answers.hasItem = true;
			answers.pinRefused = CodexUI::PinClickRefusal(target.item);
			if (const auto catalogue = CodexRecipes::GetCatalogue())
			{
				const CodexRecipes::RecipeInfo* recipe = Producing(*catalogue, target.item);
				answers.plannerPage = recipe && CodexPlanner::CanOpen(target.item, recipe->output.displayName);
			}
		}
		// One buffer per getter, so each key is copied before the next is read.
		const std::string pinKey = CodexConfig::Config::GetGamePinKey();
		const std::string plannerKey = CodexConfig::Config::GetGamePlannerKey();
		return CodexTooltipLines::Build(answers, pinKey, plannerKey);
	}

	void Init(IPluginSelf* self)
	{
		if (!self->hooks->Input || !self->hooks->UI)
			return;

		if (self->hooks->GameMenu)
			self->hooks->GameMenu->RegisterOnUIStateChanged(kUIStateMask, &OnUIStateChanged, nullptr);

		g_keysLive = true;
		g_pinKeyBinding.Bind(CodexConfig::Config::GetGamePinKey());
		g_plannerKeyBinding.Bind(CodexConfig::Config::GetGamePlannerKey());

#ifdef CODEX_DEV_BUILD
		CodexTooltipProbe::Start();
#endif
	}

	void RebindKey(const char* key, const char* combo)
	{
		if (!g_keysLive)
			return;

		if (strcmp(key, "GamePinKey") == 0)
			g_pinKeyBinding.Bind(combo);
		else if (strcmp(key, "GamePlannerKey") == 0)
			g_plannerKeyBinding.Bind(combo);
	}

	// On the game thread, from the engine tick.
	void Tick(float deltaSeconds)
	{
		if (!CodexFields::RecipeCodex.On())
			return;

		CodexTooltipWatch::Tick(deltaSeconds, (UIState() & kCursorUpBit) != 0);

		const std::string askedItem = TakePlannerAsk();
		if (!askedItem.empty())
		{
			// The recipe's own display name, as the Planner button passes it.
			if (const auto catalogue = CodexRecipes::GetCatalogue())
			{
				if (const CodexRecipes::RecipeInfo* recipe = Producing(*catalogue, askedItem))
					CodexPlanner::Launch(askedItem, recipe->output.displayName);
			}
		}
	}

	void Shutdown(IPluginSelf* self)
	{
		g_uiState.store(0, std::memory_order_relaxed);
		CodexTooltipWatch::SetConsumer(nullptr);
		TakePlannerAsk();

		if (self && self->hooks->Input && self->hooks->UI)
		{
			if (self->hooks->GameMenu)
				self->hooks->GameMenu->UnregisterOnUIStateChanged(&OnUIStateChanged, nullptr);
			g_keysLive = false;
			g_pinKeyBinding.Unbind();
			g_plannerKeyBinding.Unbind();
		}
	}
}
