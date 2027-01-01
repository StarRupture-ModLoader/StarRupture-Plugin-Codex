#include "codex_ui.h"
#include "game_tooltip_pin.h"
#include "Recipes/codex_recipes.h"
#include "Planner/codex_planner.h"
#include "Icons/codex_icons.h"
#include "plugin_images.h"
#include "plugin_go_to_item.h"
#include "plugin_go_to_item_rows.h"
#include "Plugin Core/Helpers/plugin_helpers.h"
#include "Plugin Core/Config/plugin_config.h"
#include "Plugin Core/codex_fields.h"
#include "UI/key_binding.h"
#include "UI/pin_layout.h"
#include "UI/pin_set.h"

#include "Engine_classes.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace CodexUI
{
	namespace
	{
		IPluginSelf* g_self = nullptr;

		WidgetHandle g_searchWidget = nullptr;
		PanelHandle  g_detailPanel = nullptr;

		PluginWindowHints g_searchHints{};
		PluginWidgetDesc  g_searchDesc{};
		PluginPanelDesc   g_detailDesc{};

		// Invisible one-frame widget that runs render-thread work handed over
		// from elsewhere: the detail panel's close, the saved pins' restore, a pin
		// asked for from a game menu and the tuck key - see RenderCloserWidget.
		WidgetHandle      g_closerWidget = nullptr;
		PluginWindowHints g_closerHints{};
		PluginWidgetDesc  g_closerDesc{};

		// Saved pins, put back when a recipe list is ready (see
		// RestorePinnedRecipes). Tick, on the game thread, notes each new list
		// and sets Render; the closer widget clears it, so the pins are made on
		// the render thread.
		std::shared_ptr<const CodexRecipes::Catalogue> g_restoreCatalogue;
		std::atomic<bool> g_restoreRender{ false };

		// Presses of the tuck key, counted by its callback and taken by the closer
		// widget.
		std::atomic<int>  g_tuckKeyPresses{ 0 };

		// Work handed to the closer widget, which runs it on the render thread:
		// closing the detail panel (CloseDetail) and the item a game menu asked
		// to pin (PinProductOf), which any thread may set.
		std::atomic<bool> g_closeRender{ false };
		std::atomic<bool> g_escapeCloses{ true };
		std::mutex        g_gamePinMutex;
		std::string       g_gamePinItem;
		std::string       g_gamePinName;

		// The note a refused pin click puts on screen, in a widget of its own that
		// is shown only while there is one. Any thread hands the text over in
		// g_noteAsked; the rest belongs to the render thread.
		WidgetHandle      g_noteWidget = nullptr;
		PluginWidgetDesc  g_noteDesc{};
		std::mutex        g_noteMutex;

		// What the pins hold, copied for the game thread (PinClickRefusal). The
		// render thread publishes it on every change of the pin set. The lock is
		// held only to copy it: never with another lock or across a call out.
		struct PinState
		{
			std::vector<std::string> products; // what the pinned recipes make
			bool freeSlot = false;
		};
		std::mutex        g_pinStateMutex;
		PinState          g_pinState;
		std::string       g_noteAsked;
		std::string       g_noteText;
		double            g_noteStart = 0.0;
		float             g_noteX = 0.0f;
		float             g_noteY = 0.0f;

		// The saved pin set as last read or written, one key per slot, kept so
		// Clear on the config page, which empties the values, can put them back
		// whether or not the pins are up yet. Render thread only.
		std::vector<std::string> g_savedPins;

		// Which pins are saved as collapsed, one '1' or '0' per pin in pin order
		// (the PinCollapsed value as last read or written), kept for the same reason.
		std::string g_savedCollapsed;

		void* g_inputCaptureToken = nullptr;
		bool  g_escapeRegistered = false;

		bool  g_searchVisible = false;
		bool  g_detailVisible = false;
		bool  g_justOpenedSearch = false;
		char  g_searchBuffer[256] = "";

		// Search box placeholder, naming the full-Codex key. Rebuilt each time
		// the search opens so a rebind in the config is picked up.
		std::string g_searchHint = "Search recipes and buildings...";
		void* g_selectedNativeRecipe = nullptr;
		std::string g_selectedRecipeKey;
		// The scan the pins' and the selection's native pointers belong to.
		std::shared_ptr<const CodexRecipes::Catalogue> g_followedCatalogue;

		// ImGui frame the detail panel last rendered on - lets pinned windows
		// tell whether the Codex UI (and so the mouse) is currently up.
		int   g_detailLastFrame = -1000;

		// Row of the search dropdown that Enter opens, counting recipes first,
		// then buildings. Reset to the top result by every new search; moved
		// by the Up/Down keys and by the mouse.
		int g_searchHighlight = -1; // -1: the first row that opens something
		// What is on that row, so the highlight follows it when Go to item's
		// list replaces Codex's own.
		std::string g_searchHighlightId;

		// Last mouse position the search box saw, so a resting cursor doesn't
		// fight the keyboard for the highlight.
		float g_searchMouseX = 0.0f;
		float g_searchMouseY = 0.0f;

		// Search box placement. The loader re-applies a widget's position
		// hints every frame, which would pin the box in place, so the box is
		// placed for a frame after opening and then left to ImGui so it can
		// be dragged. g_searchPos* is the top-left corner it was last placed
		// or dropped at; a drop that changes it is saved to the config.
		// g_searchSaved* is that saved spot as screen fractions (negative =
		// centred), kept here so a Clear on the config page applies at once.
		int   g_searchPlaceFrames = 0;
		bool  g_searchPlaced = false;
		float g_searchPosX = 0.0f;
		float g_searchPosY = 0.0f;
		float g_searchSavedX = -1.0f;
		// The width the player dragged the box to, at the 13px baseline font;
		// 0 or less until they have.
		float g_searchSavedWidth = -1.0f;
		bool  g_searchResized = false; // a resize not yet saved
		float g_searchSavedY = -1.0f;

		// Last display size a Codex window rendered on - places the search
		// box and pins on the frame they appear, before they can query it.
		float g_displayW = 1920.0f;
		float g_displayH = 1080.0f;

		// Set when the user clicks an output item; drives the "used in..."
		// popup listing every recipe that consumes that item as an input.
		std::string g_consumersItemName;
		std::string g_consumersItemDisplayName;
		bool        g_openConsumersPopup = false;

		// Detail panel tabs. g_requestedTab forces a tab on the next frame
		// (e.g. clicking a recipe in the building browser jumps to Recipe).
		enum class DetailTab { None, Recipe, Buildings };
		DetailTab g_requestedTab = DetailTab::None;

		// Building browser selection, by BuildingGroup::displayName so it
		// survives a recipe rescan. g_requestedTier forces a tier tab.
		std::string g_selectedBuildingGroup;
		int         g_requestedTier = 0;

		// ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap
		// Used for the (single-column) search result rows only.
		constexpr int kSelectableFlags = (1 << 1) | (1 << 4);

		// ImGuiSelectableFlags_AllowOverlap - deliberately WITHOUT
		// SpanAllColumns, since these rows live inside multi-column tables and
		// SpanAllColumns would make a click in either column's row cover the
		// whole table width, triggering whichever item happened to be drawn
		// underneath in the other column.
		constexpr int kItemSelectableFlags = (1 << 4);

		constexpr int kColumnFlagsWidthStretch = 1 << 3;
		constexpr int kTabItemFlagsSetSelected = 1 << 1;
		constexpr int kMouseCursorResizeAll = 2;

		void OnEscapePressed(EModKey key, EModKeyEvent event);
		void OnSearchKeyPressed(EModKey key, EModKeyEvent event);
		void OnCodexKeyPressed(EModKey key, EModKeyEvent event);
		void CloseSearch();
		void CloseDetail();
		void OnDetailPanelClosed(PanelHandle handle);
		void PlaceSearchBox(float fontScale);
		void PinRecipe(IModLoaderImGui* imgui, void* nativeRecipe, bool restoring = false);
		void RestorePinnedRecipes(IModLoaderImGui* imgui);
		void CommitPinnedRecipes();
		void CloseAllPins();
		bool HeldPinsFillSlots();
		void CommitPinCollapsed();
		void ArrangePins(IModLoaderImGui* imgui);
		bool IsPinned(void* nativeRecipe);
		bool IsProductPinned(const std::string& uniqueItemName);
		bool HasFreePinSlot();

		// What a right-click pin of an item would do.
		enum class PinVerdict
		{
			Pin,           // a free slot takes the recipe
			NoRecipe,      // nothing makes the item (a raw resource)
			AlreadyPinned, // a pin already makes it
			Full           // every pin slot is in use
		};
		PinVerdict JudgePin(const std::string& uniqueItemName, void*& recipe);
		PinVerdict PinRule(bool alreadyPinned, bool freeSlot, const std::string& uniqueItemName, void*& recipe);
		CodexPinRefusal::Reason RefusalOf(PinVerdict verdict);
		void PublishPinState();
		void RightClickPin(IModLoaderImGui* imgui, const std::string& uniqueItemName, void* recipe,
			bool fromGame = false, const std::string& shownName = std::string());
		void RenderPinNote(IModLoaderImGui* imgui);


		bool AnyPinHeld();

		// Hover text for a pin that can't be made, nullptr otherwise. The Pin
		// button and every right-click row share it.
		const char* PinRefusedTip(PinVerdict verdict)
		{
			switch (verdict)
			{
			case PinVerdict::Full:          return CodexPinRefusal::FullTip(HeldPinsFillSlots(), AnyPinHeld());
			case PinVerdict::AlreadyPinned: return CodexPinRefusal::kAlreadyPinnedTip;
			default:                        return nullptr;
			}
		}
		bool AnyPinned();
		void UntuckNow();
		int  PinCount();
		void SwitchSpotsWithoutPins();
		void ApplyTuckKey(int presses);

		// Rows are keyed by native recipe pointer rather than display name:
		// tiered recipes (e.g. Titanium Rod in Fabricator Tier 1 and Tier 2)
		// share a name, and ImGui would otherwise see duplicate IDs.
		void PushIDPtr(IModLoaderImGui* imgui, const void* ptr)
		{
			const auto bits = reinterpret_cast<uintptr_t>(ptr);
			imgui->PushIDInt(static_cast<int>(bits ^ (bits >> 32)));
		}

		bool InChimeraMain()
		{
			SDK::UWorld* world = PluginSdkRuntime::GetWorld();
			return world && _stricmp(world->GetName().c_str(), "ChimeraMain") == 0;
		}

		void AcquireCapture()
		{
			if (g_inputCaptureToken)
				return;
			IPluginHooks* hooks = GetHooks();
			if (hooks && hooks->UI)
				g_inputCaptureToken = hooks->UI->AcquireInputCapture();
		}

		void ReleaseCaptureIfIdle()
		{
			if (g_searchVisible || g_detailVisible)
				return;
			if (!g_inputCaptureToken)
				return;
			IPluginHooks* hooks = GetHooks();
			if (hooks && hooks->UI)
				hooks->UI->ReleaseInputCapture(g_inputCaptureToken);
			g_inputCaptureToken = nullptr;
		}

		// Escape should close whichever Codex window is open, so both
		// OpenSearch and OpenDetail register it - reference-counted via
		// g_escapeRegistered so the first one in / last one out owns it.
		// Pinned windows deliberately don't: they stay up until unpinned.
		void AcquireEscape()
		{
			if (g_escapeRegistered)
				return;
			if (g_self && g_self->hooks->Input)
				g_self->hooks->Input->RegisterKeybindByName("Escape", EModKeyEvent::Pressed, &OnEscapePressed);
			g_escapeRegistered = true;
		}

		void ReleaseEscapeIfIdle()
		{
			if (g_searchVisible || g_detailVisible)
				return;
			if (!g_escapeRegistered)
				return;
			if (g_self && g_self->hooks->Input)
				g_self->hooks->Input->UnregisterKeybindByName("Escape", EModKeyEvent::Pressed, &OnEscapePressed);
			g_escapeRegistered = false;
		}

		void OpenSearch()
		{
			if (g_searchVisible)
				return;

			g_searchVisible = true;
			g_searchBuffer[0] = '\0';
			g_justOpenedSearch = true;
			g_searchHighlight = -1;
			g_searchPlaceFrames = 1;
			g_searchPlaced = false;
			g_searchHints.height = 0.0f; // fit the empty box before resizing it
			PlaceSearchBox(1.0f);
			g_searchHint = std::string("Search recipes and buildings (") +
				CodexConfig::Config::GetCodexKey() + " opens full Codex)";

			if (g_self && g_self->hooks->UI && g_searchWidget)
				g_self->hooks->UI->SetWidgetVisible(g_searchWidget, true);

			AcquireEscape();
			AcquireCapture();
		}

		void CloseSearch()
		{
			if (!g_searchVisible)
				return;

			g_searchVisible = false;

			if (g_self && g_self->hooks->UI && g_searchWidget)
				g_self->hooks->UI->SetWidgetVisible(g_searchWidget, false);

			ReleaseEscapeIfIdle();
			ReleaseCaptureIfIdle();
		}

		void ShowDetailPanel()
		{
			// Whatever is being opened has to be seen.
			if (g_self && g_self->hooks->UI && g_detailPanel)
				g_self->hooks->UI->SetPanelCollapsed(g_detailPanel, false);

			if (g_detailVisible)
				return;

			g_detailVisible = true;
			if (g_self && g_self->hooks->UI && g_detailPanel)
				g_self->hooks->UI->SetPanelOpen(g_detailPanel);
			AcquireEscape();
			AcquireCapture();
		}

		void OpenDetail(void* nativeRecipe)
		{
			g_selectedNativeRecipe = nativeRecipe;
			const auto info = CodexRecipes::FindByNativeRecipe(nativeRecipe);
			g_selectedRecipeKey = info ? info->key : std::string();
			g_requestedTab = DetailTab::Recipe;
			ShowDetailPanel();
		}

		// Opens the building browser on a group, optionally jumping to a
		// specific tier tab (0 = leave the tier selection alone).
		void OpenBuilding(const std::string& groupName, int tier)
		{
			g_selectedBuildingGroup = groupName;
			g_requestedTier = tier;
			g_requestedTab = DetailTab::Buildings;
			ShowDetailPanel();
		}

		// Requests the host close the panel right now. This runs the shared
		// cleanup via OnDetailPanelClosed (fired synchronously by
		// SetPanelClose), the same path taken when the user clicks the
		// window's own X button - there is only one place that resets our
		// state.
		//
		// Must NOT be called from inside the panel's own render callback (or
		// from another thread while it may be rendering): the host snapshots
		// the panel's open flag before calling renderFn and writes it back
		// afterwards, silently undoing the close. Use CloseDetail() instead.
		void CloseDetailNow()
		{
			if (!g_detailVisible)
				return;

			if (g_self && g_self->hooks->UI && g_detailPanel)
				g_self->hooks->UI->SetPanelClose(g_detailPanel);
			else
				OnDetailPanelClosed(g_detailPanel);
		}

		// Defers the close to the closer widget, which the host renders after
		// every panel on the render thread - so its SetPanelClose can't be
		// overwritten by the panel render loop.
		void CloseDetail()
		{
			if (!g_detailVisible)
				return;

			if (g_self && g_self->hooks->UI && g_closerWidget)
			{
				g_closeRender = true;
				g_self->hooks->UI->SetWidgetVisible(g_closerWidget, true);
			}
			else
				CloseDetailNow();
		}

		void RenderCloserWidget(IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On())
			{
				// Dropped, so a press is never applied later.
				g_tuckKeyPresses.store(0);
				return;
			}

			if (g_self && g_self->hooks->UI && g_closerWidget)
				g_self->hooks->UI->SetWidgetVisible(g_closerWidget, false);
			// Taken after the hide: a press that lands later shows the widget again.
			const int tuckPresses = g_tuckKeyPresses.exchange(0);
			if (g_restoreRender.exchange(false))
				RestorePinnedRecipes(imgui);
			ApplyTuckKey(tuckPresses);

			std::string gamePin;
			std::string gamePinName;
			{
				std::lock_guard<std::mutex> lock(g_gamePinMutex);
				gamePin.swap(g_gamePinItem);
				gamePinName.swap(g_gamePinName);
			}
			if (!gamePin.empty())
				RightClickPin(imgui, gamePin, nullptr, true, gamePinName);

			if (g_closeRender.exchange(false))
				CloseDetailNow();
		}

		// Fired by the host whenever the panel closes, whether from our own
		// CloseDetail() (via SetPanelClose) or the user clicking the
		// window's titlebar X directly.
		void OnDetailPanelClosed(PanelHandle handle)
		{
			if (handle != g_detailPanel || !g_detailVisible)
				return;

			g_detailVisible = false;
			g_consumersItemName.clear();
			g_detailLastFrame = -1000;
			// The loader keeps a panel collapsed after a close; its own panel
			// list would reopen it as a bare title bar.
			if (g_self && g_self->hooks->UI)
				g_self->hooks->UI->SetPanelCollapsed(handle, false);

			ReleaseEscapeIfIdle();
			ReleaseCaptureIfIdle();
		}

		void OnEscapePressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed)
				return;
			if (g_searchVisible)
				CloseSearch();
			else if (g_detailVisible && g_escapeCloses.load(std::memory_order_relaxed))
				CloseDetail();
		}

		void OnSearchKeyPressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed)
				return;
			if (g_searchVisible)
				return;

			if (!InChimeraMain())
			{
				LOG_DEBUG("CodexUI: search key ignored (not in ChimeraMain)");
				return;
			}

			OpenSearch();
		}

		// Toggles the full Codex window. Opens on the last recipe viewed, or
		// the Buildings tab if nothing has been picked yet. The mod loader
		// gives an exact modifier match (Shift+N) priority over a plain bind
		// on the same key (N), so this never also opens the search box.
		void OnCodexKeyPressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed)
				return;

			if (g_detailVisible)
			{
				CloseDetail();
				return;
			}

			if (!InChimeraMain())
			{
				LOG_DEBUG("CodexUI: codex key ignored (not in ChimeraMain)");
				return;
			}

			CloseSearch();
			g_requestedTab = g_selectedNativeRecipe ? DetailTab::Recipe : DetailTab::Buildings;
			ShowDetailPanel();
		}

		// The pins belong to the render thread, so the press is only counted
		// here and the closer widget, which runs with or without a menu up,
		// acts on it in the next frame.
		void OnTuckKeyPressed(EModKey /*key*/, EModKeyEvent event)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			if (event != EModKeyEvent::Pressed)
				return;
			if (!g_self || !g_self->hooks->UI || !g_closerWidget || !InChimeraMain())
				return;

			g_tuckKeyPresses.fetch_add(1);
			g_self->hooks->UI->SetWidgetVisible(g_closerWidget, true);
		}

		// The icon beside a name + sub-line, at the default font: it grows with the
		// loader's font (PluginImages::SizeForFont).
		constexpr float kTwoLineIconAtDefault = 40.0f;
		constexpr float kOneLineIconAtDefault = 28.0f;

		float TwoLineIconSize(IModLoaderImGui* imgui)
		{
			return PluginImages::SizeForFont(imgui, kTwoLineIconAtDefault);
		}

		// Height of a row showing an icon beside a name + sub-line (the
		// sub-line is pulled up, see RenderItemRow). Sized from whichever
		// is taller, so larger UI font scales don't push the sub-line past the
		// row's clickable area.
		float TwoLineRowHeight(IModLoaderImGui* imgui, float iconSize)
		{
			const float textHeight = CodexRowSize::TwoLineTextHeight(
				imgui->GetTextLineHeight(), imgui->GetTextLineHeightWithSpacing());
			return (std::max)(iconSize, textHeight) + 4.0f;
		}

		// The icon beside one line of text (search results, the consumers popup, the
		// pinned windows): grows with the font like TwoLineIconSize.
		float OneLineIconSize(IModLoaderImGui* imgui)
		{
			return PluginImages::SizeForFont(imgui, kOneLineIconAtDefault);
		}

		// The height of a one-line row: the icon, or the text line when the font is
		// taller than the icon.
		float OneLineRowHeight(IModLoaderImGui* imgui, float iconSize)
		{
			return (std::max)(iconSize, imgui->GetTextLineHeight());
		}

		// Right-click on the item just drawn pins a recipe: `recipe` when the item
		// is that recipe's own product, otherwise the one that makes the item.
		// Items nothing makes (raw resources) do nothing. An item some pin already
		// makes, or a full set of pins, is not pinned again; the row's tooltip and
		// the log say why. True while the item is hovered and has such a reason, so
		// a caller with its own tooltip for the item can leave it out.
		bool PinOnRightClick(IModLoaderImGui* imgui, const std::string& uniqueItemName, void* recipe = nullptr)
		{
			const bool clicked = imgui->IsItemClicked(1);
			bool refused = false;
			if (imgui->IsItemHovered())
			{
				void* target = recipe;
				if (const char* tip = PinRefusedTip(JudgePin(uniqueItemName, target)))
				{
					imgui->SetItemTooltip(tip);
					refused = true;
				}
			}

			if (clicked)
				RightClickPin(imgui, uniqueItemName, recipe);
			return refused;
		}

		// Icon (if loaded) + name, as one line. Shared by every recipe list.
		void RenderRecipeLabel(IModLoaderImGui* imgui,
			const CodexRecipes::RecipeInfo& recipe, float iconSize)
		{
			CodexIcons::Draw(imgui, recipe.output.itemImage, iconSize);
			imgui->Text(recipe.displayName.c_str());
		}

		// Renders one ingredient/output row: icon + name + count (and rate,
		// if known). Clicking an input row jumps to the recipe that
		// produces that input, if one is known. Clicking the output row
		// instead opens a popup listing every recipe that consumes it, so
		// the user can browse "what uses this?" before navigating.
		// The row's ImGui id is its column and slot, never the item: the same
		// item can sit in two rows, and two rows with one id would collide.
		void RenderItemRow(IModLoaderImGui* imgui,
			const CodexRecipes::RecipeItemRef& item, float iconSize, float ratePerMinute, bool isOutput, int slot)
		{
			imgui->PushIDStr(isOutput ? "output" : "input");
			imgui->PushIDInt(slot);

			bool clicked = imgui->SelectableFull("##item_row", false, kItemSelectableFlags, 0.0f, TwoLineRowHeight(imgui, iconSize));
			PinOnRightClick(imgui, item.uniqueItemName, isOutput ? g_selectedNativeRecipe : nullptr);
			imgui->SameLine(0.0f, 0.0f);

			CodexIcons::Draw(imgui, item.itemImage, iconSize);

			imgui->BeginGroup();
			imgui->Text(item.displayName.c_str());

			char sub[64];
			if (ratePerMinute > 0.0f)
				snprintf(sub, sizeof(sub), "x%d  (%.1f/min)", item.count, ratePerMinute);
			else
				snprintf(sub, sizeof(sub), "x%d", item.count);

			// Pull the sub-line up closer to the name; the default item
			// spacing leaves it too low, bleeding past the row's bottom edge.
			imgui->SetCursorPosY(imgui->GetCursorPosY() - CodexRowSize::kSubLinePullUp);
			imgui->TextDisabled(sub);
			imgui->EndGroup();

			imgui->PopID();
			imgui->PopID();

			if (clicked && item.HasItem())
			{
				if (isOutput)
				{
					g_consumersItemName        = item.uniqueItemName;
					g_consumersItemDisplayName = item.displayName;
					g_openConsumersPopup       = true;
				}
				else
				{
					CodexRecipes::RecipeInfo producer;
					if (CodexRecipes::FindProducerOfItem(item.uniqueItemName, producer) &&
						producer.nativeRecipe != g_selectedNativeRecipe)
					{
						OpenDetail(producer.nativeRecipe);
					}
				}
			}
		}

		// Renders the "used in..." popup opened from clicking an output
		// item: a scrollable list of every recipe that consumes it, letting
		// the user jump straight to one.
		void RenderConsumersPopup(IModLoaderImGui* imgui)
		{
			if (g_openConsumersPopup)
			{
				imgui->OpenPopup("##consumers_popup", 0);
				g_openConsumersPopup = false;
			}

			if (!imgui->BeginPopup("##consumers_popup", 0))
				return;

			char title[128];
			snprintf(title, sizeof(title), "Used in (%s)", g_consumersItemDisplayName.c_str());
			imgui->Text(title);
			imgui->Separator();

			const float iconSize = OneLineIconSize(imgui);
			std::vector<CodexRecipes::RecipeInfo> consumers = CodexRecipes::FindConsumersOfItem(g_consumersItemName);
			if (consumers.empty())
			{
				imgui->TextDisabled("Not used by any known recipe.");
			}
			else if (imgui->BeginChild("##consumers_list", 320.0f, 240.0f, false))
			{
				for (const CodexRecipes::RecipeInfo& consumer : consumers)
				{
					PushIDPtr(imgui, consumer.nativeRecipe);
					bool clicked = imgui->SelectableFull("##consumer_row", false, kSelectableFlags, 0.0f, OneLineRowHeight(imgui, iconSize));
					PinOnRightClick(imgui, consumer.output.uniqueItemName, consumer.nativeRecipe);
					imgui->SameLine(0.0f, 0.0f);
					RenderRecipeLabel(imgui, consumer, iconSize);
					if (consumer.hasTierVariants)
					{
						char tierLabel[32];
						snprintf(tierLabel, sizeof(tierLabel), "(Tier %d)", consumer.minTier);
						imgui->SameLine(0.0f, 6.0f);
						imgui->TextDisabled(tierLabel);
					}
					imgui->PopID();

					if (clicked)
					{
						imgui->CloseCurrentPopup();
						OpenDetail(consumer.nativeRecipe);
					}
				}
				imgui->EndChild();
			}

			imgui->EndPopup();
		}

		// Lets the search box double as a calculator (à la Satisfactory's
		// search bar): typing "12 * 250" shows "= 3000" beneath the box
		// instead of running a recipe search.
		namespace Calculator
		{
			struct Parser
			{
				const char* p;
				bool ok = true;

				void SkipSpace() { while (*p == ' ' || *p == '\t') ++p; }

				double ParseExpr()
				{
					double lhs = ParseTerm();
					for (;;)
					{
						SkipSpace();
						if (*p == '+') { ++p; lhs += ParseTerm(); }
						else if (*p == '-') { ++p; lhs -= ParseTerm(); }
						else break;
					}
					return lhs;
				}

				double ParseTerm()
				{
					double lhs = ParseUnary();
					for (;;)
					{
						SkipSpace();
						if (*p == '*') { ++p; lhs *= ParseUnary(); }
						else if (*p == '/')
						{
							++p;
							double rhs = ParseUnary();
							if (!ok || rhs == 0.0) { ok = false; return 0.0; }
							lhs /= rhs;
						}
						else break;
					}
					return lhs;
				}

				double ParseUnary()
				{
					SkipSpace();
					if (*p == '-') { ++p; return -ParseUnary(); }
					if (*p == '+') { ++p; return ParseUnary(); }
					return ParseAtom();
				}

				double ParseAtom()
				{
					SkipSpace();
					if (*p == '(')
					{
						++p;
						double v = ParseExpr();
						SkipSpace();
						if (*p != ')') { ok = false; return 0.0; }
						++p;
						return v;
					}

					const char* start = p;
					while ((*p >= '0' && *p <= '9') || *p == '.')
						++p;
					if (p == start) { ok = false; return 0.0; }

					return std::strtod(start, nullptr);
				}
			};

			// Cheap pre-check before running the parser: only digits,
			// arithmetic operators, parens, '.' and whitespace are allowed,
			// and there must be at least one digit - otherwise a plain
			// recipe search term like "Iron Plate" would never reach here,
			// but this keeps the rejection explicit and free of parser cost.
			bool TryEvaluate(const std::string& expr, double& outResult)
			{
				bool hasDigit = false;
				for (char c : expr)
				{
					if (c >= '0' && c <= '9') { hasDigit = true; continue; }
					if (c == '+' || c == '-' || c == '*' || c == '/' ||
						c == '(' || c == ')' || c == '.' || c == ' ' || c == '\t')
						continue;
					return false;
				}
				if (!hasDigit)
					return false;

				Parser parser{ expr.c_str() };
				double result = parser.ParseExpr();
				parser.SkipSpace();
				if (!parser.ok || *parser.p != '\0')
					return false;

				outResult = result;
				return true;
			}

			std::string FormatResult(double value)
			{
				char buf[64];
				if (std::fabs(value - std::round(value)) < 1e-9 && std::fabs(value) < 1e15)
				{
					snprintf(buf, sizeof(buf), "%.0f", value);
					return buf;
				}

				snprintf(buf, sizeof(buf), "%.4f", value);
				std::string s = buf;
				size_t last = s.find_last_not_of('0');
				if (s[last] == '.')
					--last;
				s.erase(last + 1);
				return s;
			}
		}

		// Approximate height of the search box with no results/calc output
		// shown - used to anchor the window's top edge at the same place it
		// would sit if vertically centered while collapsed. The window is
		// then pinned there by its top-left corner (pivot_y = 0), so any
		// growth from results or a calculator answer expands downward only,
		// instead of the box itself drifting as height changes.
		constexpr float kSearchBoxCollapsedHeight = 60.0f;

		// The search box is intentionally non-resizable (it auto-sizes to
		// its content every frame), so at large ImGui text-scale settings
		// its fixed 440px width would clip the input text / result rows.
		// Instead, scale the width (and the collapsed-height estimate used
		// to centre it) against the user's current font size, relative to
		// ImGui's default 13px font.
		constexpr float kBaselineFontSize = 13.0f;
		constexpr float kSearchBoxBaseWidth = 440.0f;
		constexpr float kSearchBoxMinWidth = 300.0f;
		constexpr int kSearchWindowFlags = PluginWindowFlags_NoTitleBar |
			PluginWindowFlags_NoSavedSettings | PluginWindowFlags_PauseMenuMouseInputs;

		// Puts the search box where the player last dropped it, or centred
		// (as if it were collapsed) when it has never been moved. The
		// position is saved as screen fractions, so it survives a resolution
		// change.
		void PlaceSearchBox(float fontScale)
		{
			const float x = g_searchSavedX, y = g_searchSavedY;
			const bool saved = x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f;

			g_searchHints.pos_x = (saved ? x : 0.5f) * g_displayW;
			g_searchHints.pos_y = saved
				? y * g_displayH
				: g_displayH * 0.5f - kSearchBoxCollapsedHeight * fontScale * 0.5f;
		}

		// Down presses minus Up presses this frame, repeating while a key is
		// held. Read through ImGui rather than registered as keybinds: the
		// modloader withholds keybinds while an ImGui text field has focus,
		// which the search field does for as long as the player is typing.
		int SearchArrowSteps(IModLoaderImGui* imgui)
		{
			if (!imgui->IsWindowFocused(0))
				return 0;
			return (imgui->IsKeyPressed(VK_DOWN, true) ? 1 : 0) - (imgui->IsKeyPressed(VK_UP, true) ? 1 : 0);
		}

		// Called straight after a result row's Selectable: a moving mouse
		// pulls the highlight to the row under it, and a row reached with
		// the arrow keys is scrolled into view.
		void SyncSearchHighlight(IModLoaderImGui* imgui, int row, bool mouseMoved, bool keyMoved)
		{
			// Not IsItemHovered: an overlappable row reports false on the frame
			// the pointer enters it, which may be the last frame the mouse moves.
			if (mouseMoved && imgui->IsWindowHovered(0))
			{
				float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
				imgui->GetItemRectMin(&minX, &minY);
				imgui->GetItemRectMax(&maxX, &maxY);
				if (imgui->IsMouseHoveringRect(minX, minY, maxX, maxY, true))
					g_searchHighlight = row;
			}
			if (keyMoved && row == g_searchHighlight)
				imgui->SetScrollHereY(0.5f);
		}

		// Shows the move cursor over the parts of a window the player can grab
		// and drag: anywhere that is not a control.
		void ShowDragCursor(IModLoaderImGui* imgui)
		{
			if (imgui->IsWindowHovered(0) && !imgui->IsAnyItemHovered())
				imgui->SetMouseCursor(kMouseCursorResizeAll);
		}

		// ImGuiStyleVar_Alpha, for dimming one widget.
		constexpr int kStyleVarAlpha = 0;

		// The Go button and the search results' checkboxes track an item or a
		// building in the Go to item plugin, which marks where it is. That
		// plugin's API is game thread only, so the UI says what it shows and
		// queues clicks, and the tick answers with what to draw. g_goMutex guards
		// g_go and the g_search* hand-over below.
		struct TrackState
		{
			char itemKey[GOTOITEM_KEY_CHARS]; // the key a click on this answer tracks
			char rowKey[GOTOITEM_KEY_CHARS];  // the search row's first key
			bool show;
			bool tracked;
			bool dim;          // no source is known yet; the item can still be tracked
			char problem[160]; // why the last click failed, or why it is dim
		};

		enum class TrackClick { None, Track, Untrack };

		struct GoButton
		{
			char       wanted[GOTOITEM_KEY_CHARS]; // the item the recipe tab shows
			TrackClick click;                      // queued for `wanted`
			int        idleTicks;                  // ticks since the tab last drew
			TrackState state;
		};

		constexpr int kMaxRecipeResults = 10;
		constexpr int kMaxBuildingResults = 3;
		constexpr int kMaxSearchRows = kMaxRecipeResults + kMaxBuildingResults;

		static_assert(CodexRecipes::kBuildingGoToKeyChars == GOTOITEM_KEY_CHARS, "a building key fits Go to item's");

		// What a search row can track. An item row has one key; a building row
		// has one for each of its buildings.
		struct SearchRow
		{
			uint32_t kind; // GOTO_KIND_ITEM or GOTO_KIND_MAP
			char     keys[CodexRecipes::kBuildingGoToKeys][GOTOITEM_KEY_CHARS];
		};

		// What the search results show, said by the render thread.
		struct SearchAsk
		{
			bool      shown; // the results are being drawn
			char      query[256];
			SearchRow wanted[kMaxSearchRows]; // Codex's own matches: items, then buildings
			int       count;
			int       idleTicks; // ticks since the results last drew
			bool      dirty;     // the query, the rows or the actions changed
		};

		// One row of Go to item's own list, with its locations while it is tracked.
		struct SearchItem
		{
			GoToSearchRow           row;
			std::vector<GoToSource> sources;
		};

		// The answer for one of Codex's own rows, found by state.rowKey.
		struct SearchRowAnswer
		{
			TrackState              state;
			float                   nearestMeters = -1.0f;
			std::vector<GoToSource> sources;
		};

		// What the tick last answered. Never changed once published: a frame holds
		// it while drawing, so its rows can borrow the text.
		struct SearchAnswers
		{
			bool                         locations = false; // a tracked row lists its locations
			bool                         listed = false;    // `items` is Go to item's own list
			std::vector<SearchItem>      items;
			std::vector<SearchRowAnswer> rows;
			char                         more[64] = "";     // how many matches `items` leaves out
			char                         capTip[160] = "";  // why a box is blocked at the tracking cap
			char                         problem[160] = ""; // why the last click failed
		};

		static_assert(sizeof(SearchAsk::query) == sizeof(g_searchBuffer), "the whole search text");

		std::mutex  g_goMutex;
		GoButton    g_go{};
		SearchAsk   g_searchAsk{};
		std::vector<GoToItemRows::Action>    g_searchActions; // clicks for the tick
		std::shared_ptr<const SearchAnswers> g_searchAnswers; // null without the plugin

		// The rows whose location list is open (render thread only).
		std::vector<std::string> g_searchOpen;

		constexpr uint32_t kMaxSearchSources = 32; // room for picks past the nearest ones

		// The recipe tab and the search results count as closed after this many
		// ticks without a draw. More than one, as frames and ticks do not run in
		// step.
		constexpr int kGoIdleTicks = 30;

		// The search rows are asked about again this often when nothing else
		// changed: a source can become known without the change counter moving.
		constexpr int kSearchTrackRefreshTicks = 15;

		// The last click that failed, and why. It holds until the plugin's
		// change counter moves. The button and the search results each have their
		// own (game thread only).
		struct GoFailure
		{
			char     key[GOTOITEM_KEY_CHARS];
			int32_t  result;
			uint32_t changes;
		};

		GoFailure g_goFailure{};
		GoFailure g_searchFailure{};

		// A building's known locations are asked for about once a second: each
		// ask keeps Go to item's map scan running for a few seconds, so the first
		// answer can still be empty (game thread only).
		constexpr ULONGLONG kBuildingProbeMs = 1000;
		// No location is asked for once the results have not drawn for this long.
		constexpr int kBuildingProbeIdleTicks = 3;

		struct BuildingProbe
		{
			char      key[GOTOITEM_KEY_CHARS];
			ULONGLONG askedAt;
			bool      hasSource;
		};

		BuildingProbe g_buildingProbes[kMaxBuildingResults * CodexRecipes::kBuildingGoToKeys]{};

		// When the search rows were last asked about (game thread only).
		uint32_t g_searchTrackChanges = 0;
		int      g_searchTrackAge = 0;

		void ResetGoToItem()
		{
			std::lock_guard<std::mutex> lock(g_goMutex);
			g_go = {};
			g_searchAsk = {};
			g_searchActions.clear();
			g_searchAnswers.reset();
			g_goFailure = {};
			g_searchFailure = {};
			for (BuildingProbe& probe : g_buildingProbes)
				probe = {};
		}

		// A key too long for the plugin is not one of its items.
		bool IsGoToItemKey(const std::string& key)
		{
			return !key.empty() && key.size() < GOTOITEM_KEY_CHARS;
		}

		void ExpireFailure(const GoToItemApi& api, GoFailure& failure)
		{
			if (failure.result < 0 && api.GetChangeCounter() != failure.changes)
				failure.result = 0;
		}

		void RecordClick(const GoToItemApi& api, const char* key, int32_t result, GoFailure& failure)
		{
			failure.result = result < 0 ? result : 0;
			failure.changes = api.GetChangeCounter();
			strcpy_s(failure.key, key);
		}

		// Why the last click on this answer's key failed, if it did.
		void CopyFailure(const GoToItemApi& api, const GoFailure& failure, TrackState& state)
		{
			if (failure.result < 0 && strcmp(failure.key, state.itemKey) == 0)
				strncpy_s(state.problem, api.ResultToString(failure.result), _TRUNCATE);
		}

		// Game thread. Asks the plugin about one item and applies a click. The
		// table and its text are only good for this call: a RELOAD can unload the
		// plugin, so the text is copied.
		TrackState QueryTrack(const GoToItemApi& api, const char* key, TrackClick click, GoFailure& failure)
		{
			TrackState state{};
			strcpy_s(state.itemKey, key);
			strcpy_s(state.rowKey, key);

			ExpireFailure(api, failure);

			// A tracked item is always offered, so it can be untracked.
			const int32_t canTrack = api.CanTrack(key);
			const bool offered = canTrack == GOTO_OK || canTrack == GOTO_NO_LOCATION_YET;
			if (!offered && api.IsTracked(key) != 1)
				return state;

			if (click != TrackClick::None)
			{
				const int32_t result = click == TrackClick::Track ? api.TrackItem(key) : api.UntrackItem(key);
				RecordClick(api, key, result, failure);
			}

			state.tracked = api.IsTracked(key) == 1;
			state.show = offered || state.tracked;
			state.dim = !state.tracked && canTrack != GOTO_OK;

			CopyFailure(api, failure, state);
			if (!state.problem[0] && state.dim)
				strncpy_s(state.problem, api.ResultToString(canTrack), _TRUNCATE);
			return state;
		}

		// Whether Go to item knows where a building is. Asks at most every
		// kBuildingProbeMs per key, and only while `mayAsk`.
		bool HasKnownSource(const GoToItemApi& api, const char* key, bool mayAsk)
		{
			// The key's own slot, or else the one asked about longest ago.
			BuildingProbe* probe = &g_buildingProbes[0];
			for (BuildingProbe& other : g_buildingProbes)
			{
				if (strcmp(other.key, key) == 0)
				{
					probe = &other;
					break;
				}
				if (other.askedAt < probe->askedAt)
					probe = &other;
			}

			const bool known = strcmp(probe->key, key) == 0;
			const ULONGLONG now = GetTickCount64();
			if (!mayAsk || (known && now - probe->askedAt < kBuildingProbeMs))
				return known && probe->hasSource;

			GoToSource source{};
			uint32_t count = 0;
			const int32_t result = api.ListTargetSources(GOTO_KIND_MAP, key, &source, sizeof(source), 1, &count);
			strcpy_s(probe->key, key);
			probe->askedAt = now;
			probe->hasSource = result == GOTO_OK && count > 0;
			return probe->hasSource;
		}

		// Game thread. A building row's answer: a tracked building of the group,
		// so it can be unticked, or else the first one with a known location.
		TrackState QueryBuildingTrack(const GoToItemApi& api, const SearchRow& row, bool mayAsk)
		{
			TrackState state{};
			strcpy_s(state.rowKey, row.keys[0]);
			// ListTargetSources is the last of the target calls used here, so a
			// table that has it has the others too.
			if (!GOTOITEM_HAS(&api, ListTargetSources))
				return state;

			ExpireFailure(api, g_searchFailure);

			const char* offered = nullptr;
			for (const char* key : row.keys)
			{
				if (!key[0])
					break;
				if (api.IsTrackedTarget(GOTO_KIND_MAP, key) == 1)
				{
					offered = key;
					state.tracked = true;
					break;
				}
				if (!offered && HasKnownSource(api, key, mayAsk))
					offered = key;
			}
			if (!offered)
				return state;

			strcpy_s(state.itemKey, offered);
			state.show = true;
			CopyFailure(api, g_searchFailure, state);
			return state;
		}

		// Game thread. A click on a building row's checkbox. Unticking stops
		// every tracked building of the row, or the box would tick itself again.
		void ClickBuildingTrack(const GoToItemApi& api, const SearchRow& row, const char* key, TrackClick click)
		{
			if (!GOTOITEM_HAS(&api, ListTargetSources))
				return;
			if (click == TrackClick::Track)
			{
				RecordClick(api, key, api.TrackTarget(GOTO_KIND_MAP, key), g_searchFailure);
				return;
			}
			// The first failure is the one to report: its key is the first still
			// tracked, which is the one the row then answers with.
			const char* failedKey = key;
			int32_t result = GOTO_OK;
			for (const char* other : row.keys)
			{
				if (!other[0])
					break;
				if (api.IsTrackedTarget(GOTO_KIND_MAP, other) != 1)
					continue;
				const int32_t untracked = api.UntrackTarget(GOTO_KIND_MAP, other);
				if (untracked < 0 && result >= 0)
				{
					failedKey = other;
					result = untracked;
				}
			}
			RecordClick(api, failedKey, result, g_searchFailure);
		}

		// Game thread. Does nothing while the recipe tab is not being drawn.
		void TickGoButton()
		{
			char key[GOTOITEM_KEY_CHARS];
			TrackClick click;
			{
				std::lock_guard<std::mutex> lock(g_goMutex);
				if (!g_go.wanted[0])
					return;
				if (++g_go.idleTicks > kGoIdleTicks)
				{
					g_go = {};
					g_goFailure = {};
					return;
				}
				strcpy_s(key, g_go.wanted);
				click = g_go.click;
				g_go.click = TrackClick::None;
			}

			TrackState state{};
			if (const GoToItemApi* api = GoToItem::GetIfOn())
				state = QueryTrack(*api, key, click, g_goFailure);
			else
				g_goFailure = {};

			std::lock_guard<std::mutex> lock(g_goMutex);
			g_go.state = state;
		}

		// Game thread. Applies one click on the search results.
		void RunSearchAction(const GoToItemApi& api, const SearchAsk& ask, const GoToItemRows::Action& action)
		{
			using Op = GoToItemRows::Action::Op;
			if (!IsGoToItemKey(action.key))
				return;
			const char* key = action.key.c_str();
			const bool toggle = action.op == Op::Track || action.op == Op::Untrack;
			const TrackClick click = action.op == Op::Track ? TrackClick::Track : TrackClick::Untrack;

			// A building row's box stands for every building of its group.
			if (toggle && action.kind == GOTO_KIND_MAP)
			{
				for (int row = 0; row < ask.count; ++row)
				{
					if (ask.wanted[row].kind != GOTO_KIND_MAP)
						continue;
					for (const char* other : ask.wanted[row].keys)
					{
						if (strcmp(other, key) == 0)
						{
							ClickBuildingTrack(api, ask.wanted[row], key, click);
							return;
						}
					}
				}
			}

			if (!GOTOITEM_HAS(&api, RemoveTargetPick))
			{
				if (toggle && action.kind == GOTO_KIND_ITEM)
					QueryTrack(api, key, click, g_searchFailure);
				return;
			}

			int32_t result = GOTO_OK;
			switch (action.op)
			{
			case Op::Track:      result = api.TrackTarget(action.kind, key); break;
			case Op::Untrack:    result = api.UntrackTarget(action.kind, key); break;
			case Op::Select:     result = api.SelectTargetSource(action.kind, key, action.sourceKey); break;
			case Op::AddPick:    result = api.AddTargetPick(action.kind, key, action.sourceKey); break;
			case Op::RemovePick: result = api.RemoveTargetPick(action.kind, key, action.sourceKey); break;
			default:             return;
			}
			RecordClick(api, key, result, g_searchFailure);
		}

		// Game thread. A target's locations, nearest first.
		std::vector<GoToSource> ListSearchSources(const GoToItemApi& api, uint32_t kind, const char* key)
		{
			GoToSource found[kMaxSearchSources]{};
			uint32_t count = 0;
			if (api.ListTargetSources(kind, key, found, sizeof(GoToSource), kMaxSearchSources, &count) != GOTO_OK)
				return {};
			return { found, found + (std::min)(count, kMaxSearchSources) };
		}

		// Game thread. Go to item's own list for the query. False while it has
		// none to give.
		bool ListSearchItems(const GoToItemApi& api, const char* query, SearchAnswers& answers)
		{
			GoToSearchRow rows[kMaxRecipeResults]{};
			uint32_t total = 0;
			if (api.SearchRows(query, GOTO_KIND_BIT(GOTO_KIND_ITEM) | GOTO_KIND_BIT(GOTO_KIND_ORE), rows,
					sizeof(GoToSearchRow), kMaxRecipeResults, &total) != GOTO_OK)
				return false;

			const uint32_t count = (std::min)(total, static_cast<uint32_t>(kMaxRecipeResults));
			for (uint32_t index = 0; index < count; ++index)
			{
				SearchItem item{ rows[index], {} };
				if (item.row.flags & GOTO_ROW_TRACKED)
					item.sources = ListSearchSources(api, item.row.kind, item.row.key);
				answers.items.push_back(std::move(item));
			}
			if (total > count)
				snprintf(answers.more, sizeof(answers.more), "%u more. Type more to narrow the list.", total - count);
			strncpy_s(answers.capTip, api.ResultToString(GOTO_TRACKED_LIMIT), _TRUNCATE);
			return true;
		}

		// Game thread. A tracked building's distance to its nearest location.
		float TrackedDistance(const GoToItemApi& api, const char* key)
		{
			GoToTarget targets[kMaxSearchSources]{};
			uint32_t count = 0;
			if (api.ListTargets(targets, sizeof(GoToTarget), kMaxSearchSources, &count) != GOTO_OK)
				return -1.0f;
			for (uint32_t index = 0; index < (std::min)(count, kMaxSearchSources); ++index)
			{
				// Go to item may have saved the key in another case.
				if (targets[index].kind == GOTO_KIND_MAP && _stricmp(targets[index].key, key) == 0)
					return targets[index].nearestMeters;
			}
			return -1.0f;
		}

		// Game thread. Does nothing while the search results are not being drawn.
		// Asks again only when the query or the rows changed, after a click, when
		// the change counter moves, or every kSearchTrackRefreshTicks.
		void TickSearchTrack()
		{
			SearchAsk ask;
			std::vector<GoToItemRows::Action> actions;
			bool answered;
			{
				std::lock_guard<std::mutex> lock(g_goMutex);
				if (!g_searchAsk.shown)
					return;
				if (++g_searchAsk.idleTicks > kGoIdleTicks)
				{
					g_searchAsk = {};
					g_searchActions.clear();
					g_searchAnswers.reset();
					g_searchFailure = {};
					return;
				}
				ask = g_searchAsk;
				g_searchAsk.dirty = false;
				actions.swap(g_searchActions);
				answered = g_searchAnswers != nullptr;
			}

			// The table and its text are only good for this tick: a RELOAD can
			// unload the plugin, so the answers hold copies.
			const GoToItemApi* api = GoToItem::GetIfOn();
			if (!api)
			{
				g_searchFailure = {};
				for (BuildingProbe& probe : g_buildingProbes)
					probe = {};
				std::lock_guard<std::mutex> lock(g_goMutex);
				g_searchAnswers.reset();
				return;
			}

			if (answered && !ask.dirty && api->GetChangeCounter() == g_searchTrackChanges &&
				++g_searchTrackAge < kSearchTrackRefreshTicks)
				return;
			g_searchTrackAge = 0;

			// Clicks go first, so every row's answer includes them.
			for (const GoToItemRows::Action& action : actions)
				RunSearchAction(*api, ask, action);

			auto answers = std::make_shared<SearchAnswers>();
			answers->locations = GOTOITEM_HAS(api, RemoveTargetPick);
			answers->listed = answers->locations && ListSearchItems(*api, ask.query, *answers);

			const bool mayAsk = ask.idleTicks <= kBuildingProbeIdleTicks;
			for (int index = 0; index < ask.count; ++index)
			{
				const SearchRow& wanted = ask.wanted[index];
				const bool building = wanted.kind == GOTO_KIND_MAP;
				if (!wanted.keys[0][0] || (answers->listed && !building))
					continue;

				SearchRowAnswer row;
				row.state = building
					? QueryBuildingTrack(*api, wanted, mayAsk)
					: QueryTrack(*api, wanted.keys[0], TrackClick::None, g_searchFailure);
				if (answers->locations && row.state.tracked)
				{
					row.sources = ListSearchSources(*api, wanted.kind, row.state.itemKey);
					if (building)
						row.nearestMeters = TrackedDistance(*api, row.state.itemKey);
					else if (!row.sources.empty())
						row.nearestMeters = row.sources.front().distanceMeters;
				}
				answers->rows.push_back(std::move(row));
			}

			ExpireFailure(*api, g_searchFailure);
			if (g_searchFailure.result < 0)
				strncpy_s(answers->problem, api->ResultToString(g_searchFailure.result), _TRUNCATE);
			g_searchTrackChanges = api->GetChangeCounter();

			std::lock_guard<std::mutex> lock(g_goMutex);
			g_searchAnswers = std::move(answers);
		}

		// Render thread. Says what the results show and takes what the tick last
		// answered; null without the plugin.
		std::shared_ptr<const SearchAnswers> PublishSearch(
			const std::vector<const CodexRecipes::RecipeInfo*>& recipes,
			const std::vector<const CodexRecipes::BuildingGroup*>& buildings)
		{
			std::lock_guard<std::mutex> lock(g_goMutex);
			const int recipeCount = (std::min)(static_cast<int>(recipes.size()), kMaxRecipeResults);
			const int count = recipeCount +
				(std::min)(static_cast<int>(buildings.size()), kMaxBuildingResults);
			if (!g_searchAsk.shown || count != g_searchAsk.count ||
				strcmp(g_searchAsk.query, g_searchBuffer) != 0)
				g_searchAsk.dirty = true;
			g_searchAsk.shown = true;
			strcpy_s(g_searchAsk.query, g_searchBuffer);
			g_searchAsk.count = count;
			g_searchAsk.idleTicks = 0;

			for (int row = 0; row < count; ++row)
			{
				SearchRow wanted{};
				if (row < recipeCount)
				{
					wanted.kind = GOTO_KIND_ITEM;
					const std::string& item = recipes[row]->output.uniqueItemName;
					if (IsGoToItemKey(item))
						strcpy_s(wanted.keys[0], item.c_str());
				}
				else
				{
					wanted.kind = GOTO_KIND_MAP;
					static_assert(sizeof(wanted.keys) == sizeof(CodexRecipes::BuildingGroup::goToKeys), "same keys");
					memcpy(wanted.keys, buildings[row - recipeCount]->goToKeys, sizeof(wanted.keys));
				}

				if (memcmp(&g_searchAsk.wanted[row], &wanted, sizeof(wanted)) != 0)
				{
					g_searchAsk.wanted[row] = wanted;
					g_searchAsk.dirty = true;
				}
			}
			return g_searchAnswers;
		}

		void QueueSearchAction(GoToItemRows::Action action)
		{
			std::lock_guard<std::mutex> lock(g_goMutex);
			g_searchActions.push_back(std::move(action));
			g_searchAsk.dirty = true;
		}

		const SearchRowAnswer* FindRowAnswer(const SearchAnswers* answers, const char* rowKey)
		{
			if (!answers || !rowKey[0])
				return nullptr;
			for (const SearchRowAnswer& row : answers->rows)
			{
				if (strcmp(row.state.rowKey, rowKey) == 0)
					return &row;
			}
			return nullptr;
		}

		// What hovering a row with a box says: why the last click failed or why
		// it is dim, or else what the box does.
		const char* TrackTip(const GoToItemRows::Row& row, const char* problem)
		{
			if (!row.showCheckbox)
				return nullptr;
			if (problem && problem[0])
				return problem;
			if (row.tracked)
				return "Tracked in Go to item. Untick to stop tracking.";
			if (row.kind == GOTO_KIND_MAP)
				return "Track this building to show where it is.";
			return row.kind == GOTO_KIND_ORE
				? "Track this ore to show where it is."
				: "Track this item to show where it is produced.";
		}

		// Render thread. A result row without Go to item: the icon and name from
		// the row's left edge, with no tick or distance column.
		void DrawNameRow(IModLoaderImGui* imgui, const GoToItemRows::Row& row)
		{
			if (!imgui->IsItemVisible())
				return;
			imgui->SameLine(0.0f, 0.0f);
			GoToItemRows::DrawIconRow(imgui, g_self->hooks, "##icon", row.iconId, [&] {
				const float nameY = imgui->GetCursorPosY();
				const bool whole = GoToItemRows::TextFitted(imgui, row.name, false);
				if (whole && row.hint && row.hint[0])
				{
					imgui->SameLine(0.0f, -1.0f);
					imgui->SetCursorPosY(nameY);
					GoToItemRows::TextFitted(imgui, row.hint, true);
				}
			});
		}

		// Render thread. One result row: Codex's own Selectable across it, then
		// Go to item's shared columns, or only the name without the plugin.
		// True when the row itself was clicked.
		// `opens` is false for a row that opens nothing, which never takes the highlight.
		bool DrawSearchRow(IModLoaderImGui* imgui, const GoToItemRows::Row& row, int index, bool highlighted,
			bool opens, bool withGoToItem, float rowHeight, const CodexRecipes::RecipeInfo* recipe, bool mouseMoved,
			bool keyMoved, const char* capTip, GoToItemRows::Action& action, const char* rowTip)
		{
			// The selectable flag alone leaves IsItemHovered true while the box is
			// hovered; this makes the row report not hovered there (from the
			// second frame over the box).
			imgui->SetNextItemAllowOverlap();
			const bool clicked = imgui->SelectableFull("##item_row", highlighted, kSelectableFlags, 0.0f, rowHeight);
			// The row tooltip would replace the reason a pin is refused.
			if (recipe && PinOnRightClick(imgui, recipe->output.uniqueItemName, recipe->nativeRecipe))
				rowTip = nullptr;
			if (opens)
				SyncSearchHighlight(imgui, index, mouseMoved, keyMoved);
			if (withGoToItem)
				GoToItemRows::DrawResultRow(imgui, g_self->hooks, "Codex_Search", row, rowHeight, capTip, action, rowTip);
			else
				DrawNameRow(imgui, row);
			return clicked;
		}

		// Render thread. The "Nearest" line under a tracked row, and its locations
		// while they are open. True when the list was opened or closed.
		bool DrawSearchLocations(IModLoaderImGui* imgui, const GoToItemRows::Row& row,
			const std::vector<GoToSource>& sources, const char* capTip, GoToItemRows::Action& action)
		{
			GoToItemRows::Location locations[kMaxSearchSources];
			const int count = static_cast<int>((std::min)(sources.size(), static_cast<size_t>(kMaxSearchSources)));
			for (int index = 0; index < count; ++index)
			{
				const GoToSource& source = sources[index];
				locations[index] = { source.sourceKey, source.name, source.distanceMeters,
					(source.flags & GOTO_SOURCE_SELECTED) != 0 };
			}

			if (!GoToItemRows::BeginLocationsTable(imgui, "##locations"))
				return false;
			const auto found = std::find(g_searchOpen.begin(), g_searchOpen.end(), row.key);
			const bool wasOpen = found != g_searchOpen.end();
			bool open = wasOpen;
			GoToItemRows::DrawLocations(imgui, "Codex_Search", row, locations, count, open, capTip, action,
				GoToItemRows::Columns{ 0, 1, 2, 3 });
			imgui->EndTable();

			if (open == wasOpen)
				return false;
			if (open)
				g_searchOpen.emplace_back(row.key);
			else
				g_searchOpen.erase(found);
			return true;
		}

		void RenderSearchContents(IModLoaderImGui* imgui, float fontScale)
		{
			imgui->GetDisplaySize(&g_displayW, &g_displayH);

			if (g_searchPlaceFrames > 0)
			{
				// The opening frame used the last known display size and font
				// scale; this one has the real ones.
				--g_searchPlaceFrames;
				PlaceSearchBox(fontScale);
			}
			else
			{
				g_searchHints.pos_x = -1.0f;
				g_searchHints.pos_y = -1.0f;

				float posX = 0.0f, posY = 0.0f, sizeX = 0.0f, sizeY = 0.0f;
				imgui->GetWindowPos(&posX, &posY);
				imgui->GetWindowSize(&sizeX, &sizeY);
				if (!g_searchPlaced)
				{
					g_searchPosX = posX;
					g_searchPosY = posY;
					g_searchPlaced = true;
				}
				else if (imgui->IsMouseReleased(0) && (g_searchResized ||
					std::fabs(posX - g_searchPosX) > 0.5f || std::fabs(posY - g_searchPosY) > 0.5f))
				{
					if (g_searchResized)
					{
						g_searchResized = false;
						CodexConfig::Config::SetSearchBoxWidth(g_searchSavedWidth);
					}
					g_searchPosX = posX;
					g_searchPosY = posY;
					g_searchSavedX = (posX + sizeX * 0.5f) / g_displayW;
					g_searchSavedY = posY / g_displayH;
					CodexConfig::Config::SetSearchBoxPos(g_searchSavedX, g_searchSavedY);

					// Dragging or resizing the box takes focus off the field; give it back so
					// typing and Enter keep working.
					g_justOpenedSearch = true;
				}
			}

			ShowDragCursor(imgui);

			imgui->SeparatorText("Codex Search");

			const GoToItemRows::SearchFieldResult field = GoToItemRows::DrawSearchField(imgui, "Codex_Search",
				"##Codex_Search_Input", g_searchBuffer, sizeof(g_searchBuffer), g_searchHint.c_str(), g_justOpenedSearch);
			if (field.edited)
			{
				g_searchHighlight = -1;
				imgui->SetScrollY(0.0f);
			}

			// Enter is read off the field rather than bound as a global keybind:
			// the modloader only forwards keys once no ImGui widget has keyboard
			// focus, and Enter in a focused field defocuses it, so a keybind would
			// fire on a second press. The deactivated-after-edit flag also fires
			// when a click takes the focus, on the mouse-press frame and so before
			// the clicked row reports, so a press never submits. Giving the field
			// its focus back (after a checkbox or a drag) makes ImGui forget the
			// earlier edit, so an Enter that ends the field submits too.
			const bool mousePressed = imgui->IsMouseClicked(0, false) || imgui->IsMouseClicked(1, false);
			const bool submitted = !mousePressed &&
				(field.deactivatedAfterEdit || (field.deactivated && imgui->IsKeyPressed(VK_RETURN, false)));

			float mouseX = 0.0f, mouseY = 0.0f;
			imgui->GetMousePos(&mouseX, &mouseY);
			const bool mouseMoved = mouseX != g_searchMouseX || mouseY != g_searchMouseY;
			g_searchMouseX = mouseX;
			g_searchMouseY = mouseY;

			const int arrowSteps = SearchArrowSteps(imgui);

			// Nothing typed yet - just the search box, nothing else.
			const std::string term = CodexSearchRows::ToLower(g_searchBuffer);
			if (term.empty())
				return;

			// If the box holds a valid arithmetic expression, show its
			// result instead of running a recipe search.
			double calcResult = 0.0;
			if (Calculator::TryEvaluate(g_searchBuffer, calcResult))
			{
				imgui->Separator();
				char line[64];
				snprintf(line, sizeof(line), "= %s", Calculator::FormatResult(calcResult).c_str());
				imgui->Text(line);
				return;
			}

			// Held for the frame: the rows below point into it.
			const std::shared_ptr<const CodexRecipes::Catalogue> catalogue = CodexRecipes::GetCatalogue();
			if (!catalogue || catalogue->recipes.empty())
				return;

			// Best name match first, then one row per item however many tiers make it.
			std::vector<const CodexRecipes::RecipeInfo*> recipes = CodexSearchRows::OnePerKey(
				CodexSearchRows::Ranked(catalogue->recipeRows, term,
					[](const CodexRecipes::RecipeInfo* recipe) -> const std::string& { return recipe->searchName; }),
				[](const CodexRecipes::RecipeInfo* recipe) -> const std::string& { return recipe->output.uniqueItemName; },
				[](const CodexRecipes::RecipeInfo* recipe) { return recipe->minTier; });
			if (recipes.size() > kMaxRecipeResults)
				recipes.resize(kMaxRecipeResults);

			std::vector<const CodexRecipes::BuildingGroup*> buildings = CodexSearchRows::Ranked(catalogue->groupRows, term,
				[](const CodexRecipes::BuildingGroup* group) -> const std::string& { return group->searchName; });
			if (buildings.size() > kMaxBuildingResults)
				buildings.resize(kMaxBuildingResults);

			// Go to item's list can hold rows where Codex matches nothing.
			const std::shared_ptr<const SearchAnswers> answers = PublishSearch(recipes, buildings);
			const bool listed = answers && answers->listed;
			const int itemCount = static_cast<int>(listed ? answers->items.size() : recipes.size());
			const int rowCount = itemCount + static_cast<int>(buildings.size());
			if (rowCount == 0)
				return;

			// The recipe each item row opens; an ore or a raw resource has none.
			std::vector<const CodexRecipes::RecipeInfo*> itemRecipes(itemCount, nullptr);
			for (int index = 0; index < itemCount; ++index)
			{
				if (!listed)
					itemRecipes[index] = recipes[index];
				else if (answers->items[index].row.kind == GOTO_KIND_ITEM)
					itemRecipes[index] = catalogue->Producer(answers->items[index].row.key);
			}

			// The first row from `from`, going by `step`, that opens something.
			// Building rows always do. -1 when there is none.
			const auto nextOpening = [&](int from, int step)
			{
				for (int index = from; index >= 0 && index < rowCount; index += step)
				{
					if (index >= itemCount || itemRecipes[index])
						return index;
				}
				return -1;
			};
			// Each row's kind and item, or name where it has no key of its own.
			std::vector<std::string> rowIds;
			rowIds.reserve(rowCount);
			const auto addRowId = [&rowIds](uint32_t kind, const char* key, const char* name)
			{
				rowIds.push_back(std::to_string(kind) + ':' + (key[0] ? key : name));
			};
			for (int index = 0; index < itemCount; ++index)
			{
				if (listed)
				{
					const GoToSearchRow& item = answers->items[index].row;
					addRowId(item.kind, item.key, item.displayName);
				}
				else
					addRowId(GOTO_KIND_ITEM, recipes[index]->output.uniqueItemName.c_str(), recipes[index]->displayName.c_str());
			}
			for (const CodexRecipes::BuildingGroup* group : buildings)
				addRowId(GOTO_KIND_MAP, "", group->displayName.c_str());

			// A picked row stays on its item. Until the player picks one (-1), or
			// when the picked one is gone, the highlight is on the first row that
			// opens something.
			if (g_searchHighlight >= 0)
				g_searchHighlight = CodexSearchRows::FindRow(rowIds, g_searchHighlight, g_searchHighlightId);
			int highlight = g_searchHighlight;
			if (highlight < 0 || nextOpening(highlight, 1) != highlight)
				highlight = nextOpening(0, 1);
			if (arrowSteps != 0 && highlight >= 0)
			{
				const int next = nextOpening(highlight + arrowSteps, arrowSteps);
				if (next >= 0)
					highlight = next;
				g_searchHighlight = highlight;
			}

			imgui->Separator();

			const float rowHeight = GoToItemRows::RowHeight(imgui, g_self->hooks);
			const char* capTip = answers ? answers->capTip : "";
			GoToItemRows::Action action;
			bool listToggled = false;
			void* enterRecipe = nullptr;

			for (int index = 0; index < itemCount; ++index)
			{
				GoToItemRows::Row row;
				row.kind = GOTO_KIND_ITEM;
				const CodexRecipes::RecipeInfo* recipe = itemRecipes[index];
				const std::vector<GoToSource>* sources = nullptr;
				const char* problem = nullptr;
				if (listed)
				{
					const SearchItem& item = answers->items[index];
					row.kind = item.row.kind;
					row.key = item.row.key;
					row.name = item.row.displayName;
					row.hint = item.row.hint;
					row.iconId = item.row.iconId;
					row.nearestMeters = item.row.nearestMeters;
					row.tracked = (item.row.flags & GOTO_ROW_TRACKED) != 0;
					row.full = (item.row.flags & GOTO_ROW_FULL) != 0;
					if (row.tracked)
						sources = &item.sources;
					imgui->PushIDStr(row.key);
				}
				else
				{
					row.key = recipe->output.uniqueItemName.c_str();
					row.name = recipe->displayName.c_str();
					row.iconId = recipe->output.itemImage;
					const SearchRowAnswer* answer = FindRowAnswer(answers.get(), row.key);
					row.showCheckbox = answer && answer->state.show;
					// Names only without Go to item's locations.
					row.showDistance = answers && answers->locations;
					if (answer)
					{
						problem = answer->state.problem;
						row.tracked = answer->state.tracked;
						row.nearestMeters = answer->nearestMeters;
						if (answers->locations && row.tracked)
							sources = &answer->sources;
					}
					PushIDPtr(imgui, recipe->nativeRecipe);
				}

				const bool clicked = DrawSearchRow(imgui, row, index, index == highlight, recipe != nullptr,
					answers != nullptr, rowHeight, recipe, mouseMoved, arrowSteps != 0, capTip, action, TrackTip(row, problem));
				if (sources)
					listToggled |= DrawSearchLocations(imgui, row, *sources, capTip, action);
				imgui->PopID();

				if (recipe && index == highlight)
					enterRecipe = recipe->nativeRecipe;
				if (clicked && recipe)
				{
					void* target = recipe->nativeRecipe;
					CloseSearch();
					OpenDetail(target);
					return;
				}
			}

			if (listed && answers->more[0])
				imgui->TextDisabled(answers->more);

			if (itemCount > 0 && !buildings.empty())
				imgui->Separator();

			int index = itemCount;
			for (const CodexRecipes::BuildingGroup* group : buildings)
			{
				const SearchRowAnswer* answer = FindRowAnswer(answers.get(), group->goToKeys[0]);
				GoToItemRows::Row row;
				row.kind = GOTO_KIND_MAP;
				row.key = group->goToKeys[0];
				row.name = group->displayName.c_str();
				row.hint = "Building";
				row.showCheckbox = answer && answer->state.show;
				row.showDistance = answers && answers->locations;
				if (row.showCheckbox)
				{
					row.key = answer->state.itemKey; // the building a click tracks
					row.tracked = answer->state.tracked;
					row.nearestMeters = answer->nearestMeters;
				}

				imgui->PushIDStr(group->displayName.c_str());
				const bool clicked = DrawSearchRow(imgui, row, index, index == highlight, true,
					answers != nullptr, rowHeight, nullptr, mouseMoved, arrowSteps != 0, capTip, action,
					TrackTip(row, answer ? answer->state.problem : nullptr));
				if (answers && answers->locations && row.tracked)
					listToggled |= DrawSearchLocations(imgui, row, answer->sources, capTip, action);
				imgui->PopID();

				if (clicked)
				{
					std::string target = group->displayName;
					CloseSearch();
					OpenBuilding(target, 0);
					return;
				}

				++index;
			}

			// The arrows or the mouse may have picked another row.
			if (g_searchHighlight >= 0 && g_searchHighlight < rowCount)
				g_searchHighlightId = rowIds[g_searchHighlight];

			if (answers && answers->problem[0])
				imgui->TextDisabled(answers->problem);

			// A click on a box or a button took focus off the field; give it back
			// so typing, the arrow keys and Enter keep working.
			if (listToggled || action.op != GoToItemRows::Action::Op::None)
				g_justOpenedSearch = true;
			if (action.op != GoToItemRows::Action::Op::None)
				QueueSearchAction(std::move(action));

			if (submitted)
			{
				if (highlight >= itemCount)
				{
					std::string target = buildings[highlight - itemCount]->displayName;
					CloseSearch();
					OpenBuilding(target, 0);
				}
				else if (enterRecipe)
				{
					CloseSearch();
					OpenDetail(enterRecipe);
				}
			}
		}

		// The box's width is the player's to drag; its height follows what it
		// shows. ImGui refuses a resize while a window is auto-fitting, so after
		// the opening frame the height asked for is the measured one.
		void RenderSearchWidget(IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			const float fontScale = (std::max)(1.0f, imgui->GetFontSize() / kBaselineFontSize);
			float windowW = 0.0f, windowH = 0.0f;
			imgui->GetWindowSize(&windowW, &windowH);
			// ImGui truncates the size it is given to whole pixels.
			if (imgui->IsMouseDown(0) && g_searchHints.height > 0.0f &&
				std::fabs(windowW - std::trunc(g_searchHints.width)) > 0.5f)
			{
				g_searchSavedWidth = (std::max)(kSearchBoxMinWidth, windowW / fontScale);
				g_searchResized = true;
			}
			g_searchHints.width = (g_searchSavedWidth > 0.0f
				? (std::max)(kSearchBoxMinWidth, g_searchSavedWidth)
				: kSearchBoxBaseWidth) * fontScale;

			// The first cursor position is the window's top padding.
			const float topPad = imgui->GetCursorPosY();
			RenderSearchContents(imgui, fontScale);
			const float itemGap = imgui->GetFrameHeightWithSpacing() - imgui->GetFrameHeight();
			const float contentH = imgui->GetCursorPosY() - itemGap + topPad;

			// A box that would pass the bottom of the screen stops there and
			// scrolls. It never gets shorter than the empty box.
			float posX = 0.0f, posY = 0.0f;
			imgui->GetWindowPos(&posX, &posY);
			const float maxH = (std::max)(kSearchBoxCollapsedHeight * fontScale, g_displayH - posY);
			g_searchHints.height = (std::min)(contentH, maxH);
			g_searchHints.extra_window_flags = contentH > maxH
				? kSearchWindowFlags
				: kSearchWindowFlags | PluginWindowFlags_NoScrollbar;
		}

		// The Planner button, shared by the recipe tab and the pinned
		// windows.
		void RenderLaunchPlannerButton(IModLoaderImGui* imgui, const CodexRecipes::RecipeInfo& info)
		{
			if (imgui->SmallButton("Planner"))
				CodexPlanner::Launch(info.output.uniqueItemName, info.output.displayName);
			imgui->SetItemTooltip("Open a production planner for this item in your browser.");
		}

		// Render thread. Draws what the last tick answered for this item, which
		// is nothing without the plugin. Like Pin, the button reads "Tracked" and
		// is disabled once the item is tracked.
		void RenderGoToItemButton(IModLoaderImGui* imgui, const std::string& uniqueItemName)
		{
			if (!IsGoToItemKey(uniqueItemName))
				return;

			const char* key = uniqueItemName.c_str();
			TrackState state;
			{
				std::lock_guard<std::mutex> lock(g_goMutex);
				if (strcmp(g_go.wanted, key) != 0)
				{
					strcpy_s(g_go.wanted, key);
					g_go.click = TrackClick::None;
				}
				g_go.idleTicks = 0;
				state = g_go.state;
			}
			if (!state.show || strcmp(state.itemKey, key) != 0)
				return;

			imgui->SameLine(0.0f, -1.0f);
			imgui->BeginDisabled(state.tracked);
			if (state.dim)
				imgui->PushStyleVarFloat(kStyleVarAlpha, 0.6f);
			const bool clicked = imgui->SmallButton(state.tracked ? "Tracked" : "Go");
			if (state.dim)
				imgui->PopStyleVar(1);
			imgui->EndDisabled();

			const char* tooltip = "Show where this item is produced.";
			if (state.problem[0])
				tooltip = state.problem;
			else if (state.tracked)
				tooltip = "Already tracked in Go to item.";
			imgui->SetItemTooltip(tooltip);

			if (clicked)
			{
				std::lock_guard<std::mutex> lock(g_goMutex);
				g_go.click = TrackClick::Track;
			}
		}

		// A tab per tier of a recipe that a later building tier remakes, such as
		// Fabricator Tier 1 and Tier 2. Picking a tab selects that tier's
		// recipe, and `info` follows, so the rest of the page shows it.
		void RenderRecipeTierTabs(IModLoaderImGui* imgui, std::shared_ptr<const CodexRecipes::RecipeInfo>& info)
		{
			// The tiers of the recipe on show, lowest first, and the recipe the
			// tabs last agreed on: any other selection came from elsewhere.
			static std::vector<std::pair<int, void*>> tiers;
			static void* shown = nullptr;

			const auto isSelected = [](const std::pair<int, void*>& tier) { return tier.second == g_selectedNativeRecipe; };
			if (std::none_of(tiers.begin(), tiers.end(), isSelected))
			{
				tiers.clear();
				if (const auto catalogue = CodexRecipes::GetCatalogue())
				{
					for (const CodexRecipes::RecipeInfo& other : catalogue->recipes)
					{
						if (other.displayName == info->displayName)
							tiers.emplace_back(other.minTier, other.nativeRecipe);
					}
				}
				std::stable_sort(tiers.begin(), tiers.end(),
					[](const auto& a, const auto& b) { return a.first < b.first; });
			}

			const bool select = shown != g_selectedNativeRecipe;
			void* picked = nullptr;
			imgui->PushIDStr(info->displayName.c_str());
			if (imgui->BeginTabBar("##recipe_tiers", 0))
			{
				for (const auto& tier : tiers)
				{
					char label[32];
					snprintf(label, sizeof(label), "Tier %d", tier.first);
					const int flags = select && tier.second == g_selectedNativeRecipe ? kTabItemFlagsSetSelected : 0;
					PushIDPtr(imgui, tier.second);
					if (imgui->BeginTabItem(label, nullptr, flags))
					{
						picked = tier.second;
						imgui->EndTabItem();
					}
					imgui->PopID();
				}
				imgui->EndTabBar();
			}
			imgui->PopID();

			// A selection asked for this frame shows on the next one, so the tab
			// reported now is still the old one.
			if (!select && picked && picked != g_selectedNativeRecipe)
			{
				if (auto other = CodexRecipes::FindByNativeRecipe(picked))
				{
					g_selectedNativeRecipe = picked;
					g_selectedRecipeKey = other->key;
					info = std::move(other);
				}
			}
			shown = g_selectedNativeRecipe;
		}

		void RenderRecipeTab(IModLoaderImGui* imgui)
		{
			std::shared_ptr<const CodexRecipes::RecipeInfo> info =
				CodexRecipes::FindByNativeRecipe(g_selectedNativeRecipe);
			if (!info)
			{
				imgui->TextDisabled("No recipe selected. Search for one, or pick a building in the Buildings tab.");
				return;
			}

			const bool pinned = IsPinned(info->nativeRecipe);
			const bool canPin = !pinned && HasFreePinSlot();
			imgui->BeginDisabled(!canPin);
			if (imgui->SmallButton(pinned ? "Pinned" : "Pin"))
				PinRecipe(imgui, info->nativeRecipe);
			imgui->EndDisabled();
			if (!pinned && !canPin)
				imgui->SetItemTooltip(PinRefusedTip(PinVerdict::Full));
			else if (!pinned)
				imgui->SetItemTooltip("Keep this recipe on screen while you play. Right-click an item to pin its recipe.");

			imgui->SameLine(0.0f, -1.0f);
			RenderLaunchPlannerButton(imgui, *info);
			RenderGoToItemButton(imgui, info->output.uniqueItemName);

			imgui->SameLine(0.0f, 12.0f);
			imgui->SeparatorText(info->displayName.c_str());

			// With every slot held, no pin is up to close them from. On its own
			// line so Planner stays put, and it takes a second click; the second
			// half of a double-click disarms it instead.
			if (HeldPinsFillSlots())
			{
				static bool armed = false;
				static bool doubled = false;
				const bool clicked = imgui->SmallButton(armed ? "Click again to close all pins###CodexCloseAll"
						: "Close all pins###CodexCloseAll");
				// The double-click is only reported on the press, the click on release.
				if (imgui->IsItemActivated())
					doubled = imgui->IsMouseDoubleClicked(0);
				if (clicked)
				{
					if (armed && !doubled)
						CloseAllPins();
					armed = !armed;
				}
				else if (!imgui->IsItemHovered())
					armed = false;
				imgui->SetItemTooltip("None of your saved pins matches a recipe in this game. Closing them frees their slots.");
			}

			if (info->hasTierVariants)
				RenderRecipeTierTabs(imgui, info);

			// "Made in: Fabricator (Tier 1), Fabricator (Tier 2)" - each
			// building is a link into the building browser.
			imgui->Text("Made in:");
			for (size_t i = 0; i < info->buildings.size(); ++i)
			{
				const CodexRecipes::BuildingRef& building = info->buildings[i];
				imgui->SameLine(0.0f, i == 0 ? 6.0f : 0.0f);
				imgui->PushIDInt(static_cast<int>(i));
				if (imgui->TextLink(building.label.c_str()))
					OpenBuilding(building.groupName, building.tier);
				imgui->PopID();
				if (i + 1 < info->buildings.size())
				{
					imgui->SameLine(0.0f, 0.0f);
					imgui->Text(", ");
				}
			}

			char line[256];
			if (info->buildTimeSeconds > 0.0f)
				snprintf(line, sizeof(line), "Craft time: %.1fs  (%.1f/min)", info->buildTimeSeconds, info->outputsPerMinute);
			else
				snprintf(line, sizeof(line), "Craft time: unknown");
			imgui->Text(line);

			imgui->Separator();

			const float iconSize = TwoLineIconSize(imgui);

			if (imgui->BeginTable("##Codex_Detail_Columns", 2, 0))
			{
				imgui->TableSetupColumn("Inputs", kColumnFlagsWidthStretch, 1.0f);
				imgui->TableSetupColumn("Outputs", kColumnFlagsWidthStretch, 1.0f);
				imgui->TableHeadersRow();
				imgui->TableNextRow(0, 0.0f);

				imgui->TableNextColumn();
				if (info->inputs.empty())
					imgui->TextDisabled("(none)");
				for (size_t i = 0; i < info->inputs.size(); ++i)
				{
					const CodexRecipes::RecipeItemRef& input = info->inputs[i];
					const float rate = info->buildTimeSeconds > 0.0f
						? (static_cast<float>(input.count) / info->buildTimeSeconds) * 60.0f
						: 0.0f;
					RenderItemRow(imgui, input, iconSize, rate, false, static_cast<int>(i));
				}

				imgui->TableNextColumn();
				RenderItemRow(imgui, info->output, iconSize, info->outputsPerMinute, true, 0);

				imgui->EndTable();
			}

			RenderConsumersPopup(imgui);
		}

		// The recipes one building tier can craft, as a grid of icon rows.
		// Left-click opens the recipe; right-click pins it.
		void RenderTierRecipes(IModLoaderImGui* imgui,
			const CodexRecipes::BuildingTier& tier)
		{
			if (tier.recipes.empty())
			{
				imgui->TextDisabled("This building has no known recipes.");
				return;
			}

			const float iconSize = TwoLineIconSize(imgui);
			constexpr float kMinColumnWidth = 240.0f;

			float availW = 0.0f, availH = 0.0f;
			imgui->GetContentRegionAvail(&availW, &availH);
			const float fontScale = (std::max)(1.0f, imgui->GetFontSize() / kBaselineFontSize);
			const int columns = (std::max)(1, static_cast<int>(availW / (kMinColumnWidth * fontScale)));

			if (!imgui->BeginTable("##tier_recipes", columns, 0))
				return;

			for (int c = 0; c < columns; ++c)
				imgui->TableSetupColumn(nullptr, kColumnFlagsWidthStretch, 1.0f);

			for (void* nativeRecipe : tier.recipes)
			{
				const auto found = CodexRecipes::FindByNativeRecipe(nativeRecipe);
				if (!found)
					continue;
				const CodexRecipes::RecipeInfo& recipe = *found;

				imgui->TableNextColumn();
				PushIDPtr(imgui, nativeRecipe);

				bool clicked = imgui->SelectableFull("##tier_recipe", recipe.nativeRecipe == g_selectedNativeRecipe,
					kItemSelectableFlags, 0.0f, TwoLineRowHeight(imgui, iconSize));
				const bool rightClicked = imgui->IsItemClicked(1);
				if (imgui->IsItemHovered())
				{
					void* target = nativeRecipe;
					const char* refused = PinRefusedTip(JudgePin(recipe.output.uniqueItemName, target));
					char tip[96];
					snprintf(tip, sizeof(tip), "Click to view. %s", refused ? refused : "Right-click to pin.");
					imgui->SetTooltip(tip);
				}
				imgui->SameLine(0.0f, 0.0f);

				CodexIcons::Draw(imgui, recipe.output.itemImage, iconSize);

				imgui->BeginGroup();
				imgui->Text(recipe.displayName.c_str());
				char sub[64];
				if (recipe.outputsPerMinute > 0.0f)
					snprintf(sub, sizeof(sub), "%.1f/min", recipe.outputsPerMinute);
				else
					snprintf(sub, sizeof(sub), "x%d", recipe.output.count);
				imgui->SetCursorPosY(imgui->GetCursorPosY() - CodexRowSize::kSubLinePullUp);
				imgui->TextDisabled(sub);
				imgui->EndGroup();

				imgui->PopID();

				if (rightClicked)
					RightClickPin(imgui, recipe.output.uniqueItemName, nativeRecipe);
				else if (clicked)
					OpenDetail(nativeRecipe);
			}

			imgui->EndTable();
		}

		void RenderBuildingsTab(IModLoaderImGui* imgui)
		{
			const std::shared_ptr<const CodexRecipes::Catalogue> catalogue = CodexRecipes::GetCatalogue();
			if (!catalogue)
			{
				imgui->TextDisabled("Recipes are still loading...");
				return;
			}

			const std::vector<CodexRecipes::BuildingGroup>& groups = catalogue->groups;
			if (groups.empty())
			{
				imgui->TextDisabled("No crafting buildings found.");
				return;
			}

			const CodexRecipes::BuildingGroup* selected = nullptr;
			for (const CodexRecipes::BuildingGroup& group : groups)
			{
				if (group.displayName == g_selectedBuildingGroup)
					selected = &group;
			}
			if (!selected)
			{
				selected = &groups.front();
				g_selectedBuildingGroup = selected->displayName;
			}

			const float fontScale = (std::max)(1.0f, imgui->GetFontSize() / kBaselineFontSize);

			if (imgui->BeginChild("##building_list", 190.0f * fontScale, 0.0f, true))
			{
				for (const CodexRecipes::BuildingGroup& group : groups)
				{
					imgui->PushIDStr(group.displayName.c_str());
					if (imgui->Selectable(group.displayName.c_str(), &group == selected))
					{
						g_selectedBuildingGroup = group.displayName;
						g_requestedTier = 0;
					}
					imgui->PopID();
				}
			}
			imgui->EndChild();

			imgui->SameLine(0.0f, 8.0f);

			if (imgui->BeginChild("##building_recipes", 0.0f, 0.0f, false))
			{
				imgui->SeparatorText(selected->displayName.c_str());

				if (selected->tiers.size() == 1)
				{
					RenderTierRecipes(imgui, selected->tiers.front());
				}
				else if (imgui->BeginTabBar("##building_tiers", 0))
				{
					for (const CodexRecipes::BuildingTier& tier : selected->tiers)
					{
						char label[32];
						snprintf(label, sizeof(label), "Tier %d", tier.tier);
						const int flags = g_requestedTier == tier.tier ? kTabItemFlagsSetSelected : 0;
						if (imgui->BeginTabItem(label, nullptr, flags))
						{
							RenderTierRecipes(imgui, tier);
							imgui->EndTabItem();
						}
					}
					imgui->EndTabBar();
				}
				g_requestedTier = 0;
			}
			imgui->EndChild();
		}

		// Runs on every frame the Codex window is drawn, collapsed or not.
		void TrackDetailPanel(IModLoaderImGui* imgui)
		{
			// Opened from the mod loader's own panel list rather than via
			// OpenDetail - adopt it so Escape and our state track it too.
			if (!g_detailVisible)
			{
				g_detailVisible = true;
				AcquireEscape();
				AcquireCapture();
				if (!g_selectedNativeRecipe && g_requestedTab == DetailTab::None)
					g_requestedTab = DetailTab::Buildings;
			}
			g_detailLastFrame = imgui->GetFrameCount();
		}

		void FollowCatalogue();

		void RenderDetailWidget(IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			FollowCatalogue();

			TrackDetailPanel(imgui);

			// Opens the search box over this window; picking a result then
			// navigates here instead of opening a new window.
			if (imgui->Button("Search"))
				OpenSearch();

			if (AnyPinned())
			{
				imgui->SameLine(0.0f, 6.0f);
				if (imgui->Button("Arrange pins"))
					ArrangePins(imgui);
			}

			const DetailTab requested = g_requestedTab;
			g_requestedTab = DetailTab::None;

			if (imgui->BeginTabBar("##codex_tabs", 0))
			{
				if (imgui->BeginTabItem("Recipe", nullptr, requested == DetailTab::Recipe ? kTabItemFlagsSetSelected : 0))
				{
					RenderRecipeTab(imgui);
					imgui->EndTabItem();
				}
				if (imgui->BeginTabItem("Buildings", nullptr, requested == DetailTab::Buildings ? kTabItemFlagsSetSelected : 0))
				{
					RenderBuildingsTab(imgui);
					imgui->EndTabItem();
				}
				imgui->EndTabBar();
			}
		}

		// ------------------------------------------------------------------
		// Pinned recipes
		//
		// Each pin is its own always-visible widget window. Widgets never
		// acquire input capture on their own, and the modloader only feeds
		// ImGui the mouse while something holds capture or the Escape menu is
		// open (there only to windows that opt in, as the pins do) - so with
		// only pins on screen, the game keeps every mouse/keyboard input.
		// Whenever one of those is up (the Codex search/detail, the
		// modloader's F2 overlay, the Escape menu) any pin can be dragged and
		// the others follow it, tiled or cascaded (Grouped), or every pin is
		// dragged on its own (Ungrouped); the
		// Open/Planner buttons and the close X on the title bar only show while
		// the Codex itself or the Escape menu is open.
		//
		// Widget render callbacks carry no user data, so a fixed pool of
		// slots each gets its own template-instantiated callback.
		// ------------------------------------------------------------------
		constexpr int kMaxPins = CodexPinLayout::kMaxPins;

		// Where a pinned window sits on screen: top-left corner and size, in
		// pixels. Measured from the window every frame; valid once it has
		// rendered.
		struct PinRect
		{
			float x = 0.0f;
			float y = 0.0f;
			float w = 0.0f;
			float h = 0.0f;
			bool  valid = false;
		};

		// A pin easing from where it was to its new spot (CodexPinLayout::GlideAt).
		// The spot it is heading for is `to`; the in-between frames are only ever
		// requested as the window's position, never saved.
		struct PinGlide
		{
			bool                   active = false;
			CodexPinLayout::Point  from;
			CodexPinLayout::Point  to;
			float                  elapsed = 0.0f;
		};

		struct PinSlot
		{
			void*             nativeRecipe = nullptr;
			std::string       recipeKey; // the recipe's asset name, as saved between sessions
			WidgetHandle      widget = nullptr;
			PluginWidgetDesc  desc{};
			PluginWindowHints hints{};
			PinRect           rect;
			char              title[192] = "";
			bool              dragging = false;
			float             dragFromX = 0.0f;
			float             dragFromY = 0.0f;
			float             grabX = 0.0f; // where in the window the drag took hold
			float             grabY = 0.0f;
			bool              placePending = false; // ungrouped: a new pin waiting for its size to be placed
			bool              placeWait = false;    // ... and for its window to have been drawn once, so the size is its own
			bool              applyFree = false;    // ungrouped: put the window at its saved spot
			PinGlide          glide;                // easing to a new spot on its own
			bool              fresh = false;        // just pinned: its first spot is taken at once, not eased to
			bool              restoring = false;    // ungrouped: a saved pin, back at its saved spot rather than a new pin's
			bool              collapsed = false;    // asked to be only its title bar (saved with the pin)
			float             collapseT = 1.0f;     // 1 = the whole card, 0 = the title bar; eased towards `collapsed`
			float             fullH = 0.0f;         // the whole card's height, measured while it is up
			bool              sizedFixed = false;   // the window's height is held (easing or collapsed), not sized to its content
		};

		PinSlot  g_pins[kMaxPins];

		// How the pins are laid out, from the config. The lead pin (the one
		// pinned first) is the one that moves; a drag of any pin carries it,
		// and the rest follow it.
		// Each arrangement remembers where the lead was last dropped, as a
		// fraction of the screen (its top-left corner) so it survives a
		// resolution change. Written to the config when a drag ends, never
		// per frame.
		struct PinAnchor
		{
			float x = 0.0f;
			float y = 0.0f;
			bool  set = false;
		};

		using PinEdge = CodexPinLayout::Edge;

		struct PinSettings
		{
			bool      cascade = false;
			PinEdge   edge = PinEdge::Right;
			int       gap = CodexPinLayout::kGapDefault; // pixels between tiles
			bool      center = true;
			PinAnchor anchors[2]; // indexed by `cascade`
			bool      free = false; // ungrouped: every pin has its own spot
			PinAnchor freeAnchors[kMaxPins]; // ungrouped: each pin's spot, in pin order
		};

		PinSettings g_pinSettings;

		// Saved pins with no window: all of them until the first recipe list is
		// ready, then those it does not have. Render thread only.
		using HeldPin = CodexPinSet::Held<PinAnchor>;
		std::vector<HeldPin> g_held;

		constexpr int kPinWindowFlags = PluginWindowFlags_AlwaysAutoResize | PluginWindowFlags_NoSavedSettings |
			PluginWindowFlags_PauseMenuMouseInputs;

		// A card held at a fixed height shows no scrollbar and ignores the mouse
		// wheel (ImGuiWindowFlags_NoScrollWithMouse, which the SDK has no name for).
		constexpr int kPinHeldFlags = PluginWindowFlags_NoScrollbar | (1 << 4);

		// What a pin restored under a saved tuck carries until it is placed: nothing
		// of its window is drawn (no title bar, no background, so no border) and it
		// takes no mouse. Its content is drawn at no alpha and starts one title bar
		// lower, so the window measures as it will when it is shown.
		constexpr int kPinUnseenFlags = PluginWindowFlags_NoTitleBar | PluginWindowFlags_NoBackground |
			PluginWindowFlags_NoMouseInputs;

		// The pin layer arrow: one button above the pins that tucks them into itself
		// and brings them back out (see CodexPinLayout::PinLayerNow). It is a widget
		// of its own, so it stays up and clickable while the pins are tucked away.
		WidgetHandle      g_layerWidget = nullptr;
		PluginWindowHints g_layerHints{};
		PluginWidgetDesc  g_layerDesc{};
		bool              g_layerShown = false; // the widget's visibility as last set

		// The player's choice. It holds on every screen, not only in a menu, and is
		// saved (PinsTucked) when it changes. It is written by the arrow's click,
		// so it is atomic.
		std::atomic<bool> g_pinsTucked{ false };

		// The saved choice was tucked and the restored pins are not tucked yet: they
		// are drawn and placed first, so the tuck can take them in as they are, with
		// no animation. Render thread; set by LoadSavedPins at init, before any widget shows.
		bool g_tuckRestore = false;
		int  g_tuckSettleChecks = 0; // UpdatePinLayer runs that found every pin drawn
		constexpr int kTuckSettleChecks = 4;

		// How far the pins have tucked into the arrow: 0 = out, as they are
		// drawn, 1 = in. The pins' windows are hidden while it is above 0 and the
		// arrow draws the cards shrinking. Render thread only.
		float g_tuckT = 0.0f;

		// The tuck under way was asked for by its key, so it is animated even with
		// no arrow on screen. Render thread only.
		bool g_tuckEase = false;

		// The tuck key as it was registered, which unregisters it even after a
		// rebind or a clear, and as the config has it now, for the tooltip.
		std::string g_tuckKeyShown;

		// The arrow's window is empty until its spot is worked out, so the first
		// frames it is shown on are spent measuring: the button is drawn from the
		// third, once the window has its size and a spot for it.
		int g_layerPlaceFrames = 0;
		constexpr int kLayerPlaceFrames = 2;

		// The arrow and the tuck, as of the last UpdatePinLayer.
		CodexPinLayout::PinLayerState g_layerState;

		KeyBinding g_searchKeyBinding{ &OnSearchKeyPressed };
		KeyBinding g_codexKeyBinding{ &OnCodexKeyPressed };
		KeyBinding g_tuckKeyBinding{ &OnTuckKeyPressed };

		void SetPinLayerArrowShown(bool shown)
		{
			if (shown == g_layerShown || !g_layerWidget || !g_self || !g_self->hooks->UI)
				return;
			g_layerShown = shown;
			g_self->hooks->UI->SetWidgetVisible(g_layerWidget, shown);
		}

		// Set when the lead pin has to be put back at its anchor: the layout
		// was changed in the config, the old lead was unpinned, the screen
		// size changed, or the player asked for Arrange pins.
		bool  g_pinReanchor = false;
		float g_pinAnchoredW = 0.0f;
		float g_pinAnchoredH = 0.0f;
		float g_pinAnchoredLeadW = 0.0f; // the lead's width when it was last placed

		// Ungrouped, set when the pin grouping was changed, when the saved spots
		// were edited by hand, or when they were cleared (every pin is placed
		// again as if just pinned). The first pin's render acts on them.
		bool g_pinModeChanged = false;
		bool g_pinApplyFree = false;
		bool g_pinRespawn = false;

		// Ungrouped, set once the player has dragged a pin by hand (or the saved
		// spots came from an earlier session): centering then leaves the pins
		// alone when a pin is added or removed. Clear and Arrange reset it.
		bool g_pinHandPlaced = false;

		// Grouped, a follower was pressed: the first pin takes the drag up on its
		// next render, as if it had been grabbed itself, so the whole group moves
		// by the mouse's move. The mouse position is where the press landed.
		struct PinGrab
		{
			bool  pending = false;
			float mouseX = 0.0f;
			float mouseY = 0.0f;
		};
		PinGrab g_pinGrab;

		// The PinLayout was changed while pins were up (the edge it was before):
		// the first pin's render moves the pins to the closest equivalent spot.
		bool    g_pinSwitchPending = false;
		PinEdge g_pinSwitchFrom = PinEdge::Right;

		// Pins that move on their own ease to their new spot. For this long after
		// such a move was set off (a pin added or removed, a layout switch, Clear,
		// Arrange), a pin whose spot changes glides instead of jumping.
		constexpr float kPinGlideWindow = 0.4f;

		// How long a pin takes to collapse to its title bar or open back up, and
		// to tuck into the layer arrow or come back out of it.
		constexpr float kCollapseSeconds = 0.15f;
		float  g_pinGlideWindow = 0.0f;
		double g_pinLastTime = 0.0;
		float  g_pinDeltaTime = 0.0f;

		// One "0.1234,0.5678" entry, with room to spare.
		constexpr int kPinOffsetBufferSize = 32;

		// All the ungrouped entries, joined with ";".
		constexpr int kPinFreeOffsetsBufferSize = kPinOffsetBufferSize * kMaxPins;

		// One saved pin's key: the config holds a value of up to this many
		// characters, and an asset name takes a fraction of it.
		constexpr int kPinKeyBufferSize = static_cast<int>(CodexPinSet::kMaxValueLen) + 1;

		// The PinCollapsed value: a character per pin.
		constexpr int kPinsBufferSize = kMaxPins + 1;

		// The old single value of all the pins, as the first pin save kept it.
		constexpr int kLegacyPinnedRecipesBufferSize = 1024;

		// A drop that moves the window less than this is a click, not a drag.
		constexpr float kPinDragThreshold = 0.5f;

		PinAnchor ParsePinAnchor(const char* text)
		{
			PinAnchor anchor;
			if (sscanf_s(text, "%f,%f", &anchor.x, &anchor.y) == 2)
				anchor.set = anchor.x >= 0.0f && anchor.x <= 1.0f && anchor.y >= 0.0f && anchor.y <= 1.0f;
			return anchor;
		}

		PinAnchor ReadPinAnchor(bool cascade)
		{
			char text[kPinOffsetBufferSize];
			CodexConfig::Config::GetPinOffset(cascade, text, sizeof(text));
			return ParsePinAnchor(text);
		}

		void WritePinAnchor(bool cascade, const PinAnchor& anchor)
		{
			char text[kPinOffsetBufferSize] = "";
			if (anchor.set)
				snprintf(text, sizeof(text), "%.4f,%.4f", anchor.x, anchor.y);
			CodexConfig::Config::SetPinOffset(cascade, text);
		}

		PinEdge ParsePinEdge(const char* layout)
		{
			return _stricmp(layout, "Left") == 0 ? PinEdge::Left
				: _stricmp(layout, "Top") == 0 ? PinEdge::Top
				: PinEdge::Right;
		}

		// The ungrouped spots as "x,y;x,y;..." in pin order; an unset spot is an
		// empty entry, and nothing set at all is an empty string.
		void ParsePinFreeAnchors(const char* text, PinAnchor* out)
		{
			for (int k = 0; k < kMaxPins; ++k)
			{
				out[k] = ParsePinAnchor(text);
				const char* next = strchr(text, ';');
				text = next ? next + 1 : "";
			}
		}

		void FormatPinFreeAnchors(const PinAnchor* anchors, char* text, int size)
		{
			int last = -1;
			for (int k = 0; k < kMaxPins; ++k)
				if (anchors[k].set)
					last = k;

			text[0] = '\0';
			int used = 0;
			for (int k = 0; k <= last && used < size; ++k)
			{
				if (anchors[k].set)
					used += snprintf(text + used, size - used, "%s%.4f,%.4f", k ? ";" : "", anchors[k].x, anchors[k].y);
				else
					used += snprintf(text + used, size - used, "%s", k ? ";" : "");
			}
		}

		bool SamePinAnchor(const PinAnchor& a, const PinAnchor& b)
		{
			return a.set == b.set && a.x == b.x && a.y == b.y;
		}

		// Takes up new pin options. A change to the arrangement, the edge or
		// the current arrangement's anchor moves the lead pin to match.
		void ApplyPinSettings(const PinSettings& next)
		{
			if (!SamePinAnchor(next.anchors[next.cascade ? 1 : 0], g_pinSettings.anchors[next.cascade ? 1 : 0]) ||
				next.cascade != g_pinSettings.cascade || next.edge != g_pinSettings.edge)
				g_pinReanchor = true;

			if (next.edge != g_pinSettings.edge)
			{
				if (!g_pinSwitchPending)
					g_pinSwitchFrom = g_pinSettings.edge;
				g_pinSwitchPending = true;
			}

			if (next.free != g_pinSettings.free)
				g_pinModeChanged = true;

			// Layout changes move the pins on their own: they glide. (A drop saved
			// and read back rounded is not one.)
			const int arrangement = next.cascade ? 1 : 0;
			if (next.cascade != g_pinSettings.cascade || next.edge != g_pinSettings.edge || next.gap != g_pinSettings.gap ||
				next.center != g_pinSettings.center || next.anchors[arrangement].set != g_pinSettings.anchors[arrangement].set)
				g_pinGlideWindow = kPinGlideWindow;

			// Ungrouped, turning centering on is a layout change too: the pins
			// nobody placed by hand are placed again.
			if (next.free && next.center != g_pinSettings.center && !g_pinHandPlaced)
				g_pinRespawn = true;

			bool anySet = false, wasSet = false, changed = false;
			for (int k = 0; k < kMaxPins; ++k)
			{
				anySet = anySet || next.freeAnchors[k].set;
				wasSet = wasSet || g_pinSettings.freeAnchors[k].set;
				changed = changed || !SamePinAnchor(next.freeAnchors[k], g_pinSettings.freeAnchors[k]);
			}
			if (changed && !anySet && wasSet)
			{
				g_pinRespawn = true; // cleared
				g_pinHandPlaced = false;
				g_pinGlideWindow = kPinGlideWindow;
			}
			else if (changed)
				g_pinApplyFree = true; // edited by hand

			g_pinSettings = next;
		}

		// Splits the spots as saved (by saved slot, held pins included) into the
		// held pins' own and those of the pins that are up.
		void TakeSavedSpots(const PinAnchor* saved, PinAnchor* up)
		{
			const std::vector<PinAnchor> rest =
				CodexPinSet::TakeSpots(std::vector<PinAnchor>(saved, saved + kMaxPins), g_held);
			for (int k = 0; k < kMaxPins; ++k)
				up[k] = k < static_cast<int>(rest.size()) ? rest[k] : PinAnchor{};
		}

		// Saves the ungrouped spots. The in-memory copy is rounded as the text
		// is, so the config's own change notice finds it equal.
		void CommitPinFreeAnchors()
		{
			const auto round = [](PinAnchor& anchor) {
				char text[kPinOffsetBufferSize] = "";
				if (anchor.set)
					snprintf(text, sizeof(text), "%.4f,%.4f", anchor.x, anchor.y);
				anchor = ParsePinAnchor(text);
			};
			for (PinAnchor& anchor : g_pinSettings.freeAnchors)
				round(anchor);
			std::vector<PinAnchor> own;
			for (HeldPin& pin : g_held)
			{
				round(pin.spot);
				own.push_back(pin.spot);
			}

			std::vector<PinAnchor> saved = CodexPinSet::Interleave(
				std::vector<PinAnchor>(g_pinSettings.freeAnchors, g_pinSettings.freeAnchors + kMaxPins),
				own, g_held, kMaxPins);
			saved.resize(kMaxPins);
			char text[kPinFreeOffsetsBufferSize];
			FormatPinFreeAnchors(saved.data(), text, sizeof(text));
			CodexConfig::Config::SetPinFreeOffsets(text);
		}

		// Reads every pin option from the config, at startup.
		void LoadPinSettings()
		{
			PinSettings next;
			next.cascade = _stricmp(CodexConfig::Config::GetPinArrangement(), "Cascade") == 0;
			next.edge = ParsePinEdge(CodexConfig::Config::GetPinLayout());
			next.gap = CodexConfig::Config::GetPinGap();
			next.center = CodexConfig::Config::GetPinCentering();
			next.anchors[0] = ReadPinAnchor(false);
			next.anchors[1] = ReadPinAnchor(true);
			next.free = _stricmp(CodexConfig::Config::GetPinGrouping(), "Ungrouped") == 0;
			char text[kPinFreeOffsetsBufferSize];
			CodexConfig::Config::GetPinFreeOffsets(text, sizeof(text));
			ParsePinFreeAnchors(text, next.freeAnchors);
			// Spots saved by an earlier session may have been placed by hand.
			for (const PinAnchor& anchor : next.freeAnchors)
				g_pinHandPlaced = g_pinHandPlaced || anchor.set;
			ApplyPinSettings(next);
			// Starting up is not a layout change: nothing is switched or eased.
			g_pinSwitchPending = false;
			g_pinGlideWindow = 0.0f;
		}

		// Live edits arrive here with the new value; the config file itself
		// is only written afterwards.
		void OnConfigChanged(const char* section, const char* key, const char* newValue)
		{
			if (!section || !key || !newValue || strcmp(section, "Menu") != 0)
				return;

			if (strcmp(key, "EscapeCloses") == 0)
			{
				g_escapeCloses.store(_stricmp(newValue, "true") == 0 || strcmp(newValue, "1") == 0,
					std::memory_order_relaxed);
				return;
			}

			if (strcmp(key, "SearchBoxWidth") == 0)
			{
				g_searchSavedWidth = static_cast<float>(atof(newValue));
				return;
			}

			// A cleared or hand-edited search box spot: re-place an open box.
			const bool searchX = strcmp(key, "SearchBoxX") == 0;
			if (searchX || strcmp(key, "SearchBoxY") == 0)
			{
				(searchX ? g_searchSavedX : g_searchSavedY) = static_cast<float>(atof(newValue));
				if (g_searchVisible)
				{
					g_searchPlaceFrames = 1;
					g_searchPlaced = false;
				}
				return;
			}

			// Clear on the config page empties these too, but it only resets
			// positions: the saved pins stay, so put their copy back. The
			// loader writes the table's value to disk after this returns.
			if (strncmp(key, "PinnedRecipe", 12) == 0)
			{
				const int slot = key[12] - '1';
				if (slot >= 0 && slot < kMaxPins && key[13] == '\0' && newValue[0] == '\0' &&
					slot < static_cast<int>(g_savedPins.size()) && !g_savedPins[slot].empty())
					CodexConfig::Config::SetPinnedRecipe(slot, g_savedPins[slot].c_str());
				return;
			}

			// Likewise the saved collapsed state.
			if (strcmp(key, "PinCollapsed") == 0)
			{
				if (newValue[0] == '\0' && !g_savedCollapsed.empty())
					CodexConfig::Config::SetPinCollapsed(g_savedCollapsed.c_str());
				return;
			}

			// And the tuck.
			if (strcmp(key, "PinsTucked") == 0)
			{
				if (newValue[0] == '\0' && (g_tuckRestore || g_pinsTucked.load(std::memory_order_relaxed)))
					CodexConfig::Config::SetPinsTucked(true);
				return;
			}

			if (strcmp(key, "TuckKey") == 0)
			{
				g_tuckKeyShown = newValue;
				g_tuckKeyBinding.Bind(newValue);
				return;
			}

			// The other keys, for the same reason (see KeyBinding).
			if (strcmp(key, "SearchKey") == 0)
			{
				g_searchKeyBinding.Bind(newValue);
				return;
			}

			if (strcmp(key, "CodexKey") == 0)
			{
				g_codexKeyBinding.Bind(newValue);
				return;
			}

			if (strcmp(key, "GamePinKey") == 0 || strcmp(key, "GamePlannerKey") == 0)
			{
				CodexTooltipPin::RebindKey(key, newValue);
				return;
			}

			PinSettings next = g_pinSettings;
			if (strcmp(key, "PinArrangement") == 0)
				next.cascade = _stricmp(newValue, "Cascade") == 0;
			else if (strcmp(key, "PinLayout") == 0)
				next.edge = ParsePinEdge(newValue);
			else if (strcmp(key, "PinSpacing") == 0)
				next.gap = CodexPinLayout::GapFromText(newValue);
			else if (strcmp(key, "PinCentering") == 0)
				next.center = _stricmp(newValue, "true") == 0 || strcmp(newValue, "1") == 0;
			else if (strcmp(key, "PinTileOffset") == 0)
				next.anchors[0] = ParsePinAnchor(newValue);
			else if (strcmp(key, "PinCascadeOffset") == 0)
				next.anchors[1] = ParsePinAnchor(newValue);
			else if (strcmp(key, "PinGrouping") == 0)
				next.free = _stricmp(newValue, "Ungrouped") == 0;
			else if (strcmp(key, "PinFreeOffsets") == 0)
			{
				PinAnchor saved[kMaxPins];
				ParsePinFreeAnchors(newValue, saved);
				TakeSavedSpots(saved, next.freeAnchors);
			}
			else
				return;

			ApplyPinSettings(next);
			// With only held pins there is no window to measure, so a changed edge
			// moves and saves their spots now: a quit would otherwise lose it.
			if (g_pinSwitchPending && PinCount() == 0 && !g_held.empty())
				SwitchSpotsWithoutPins();
		}

		bool CodexUIActive(IModLoaderImGui* imgui)
		{
			return g_searchVisible || imgui->GetFrameCount() - g_detailLastFrame <= 1;
		}

		bool IsPinned(void* nativeRecipe)
		{
			for (const PinSlot& slot : g_pins)
			{
				if (slot.nativeRecipe && slot.nativeRecipe == nativeRecipe)
					return true;
			}
			return false;
		}

		// True when a pinned recipe makes this item, whichever tier variant of it.
		bool IsProductPinned(const std::string& uniqueItemName)
		{
			for (const PinSlot& slot : g_pins)
			{
				const auto pinned = CodexRecipes::FindByNativeRecipe(slot.nativeRecipe);
				if (pinned && pinned->output.uniqueItemName == uniqueItemName)
					return true;
			}
			return false;
		}

		// The rule of a pin click. `recipe` is set to the one that makes the item
		// when the caller has none. Any thread.
		PinVerdict PinRule(bool alreadyPinned, bool freeSlot, const std::string& uniqueItemName, void*& recipe)
		{
			if (alreadyPinned)
				return PinVerdict::AlreadyPinned;
			if (!recipe)
			{
				CodexRecipes::RecipeInfo producer;
				if (!CodexRecipes::FindProducerOfItem(uniqueItemName, producer))
					return PinVerdict::NoRecipe;
				recipe = producer.nativeRecipe;
			}
			return freeSlot ? PinVerdict::Pin : PinVerdict::Full;
		}

		// Judges a right-click pin of an item. `recipe` is the recipe to pin when the
		// caller has one; otherwise it is set to the one that makes the item.
		PinVerdict JudgePin(const std::string& uniqueItemName, void*& recipe)
		{
			const bool pinned = recipe ? IsPinned(recipe) : IsProductPinned(uniqueItemName);
			return PinRule(pinned, HasFreePinSlot(), uniqueItemName, recipe);
		}

		CodexPinRefusal::Reason RefusalOf(PinVerdict verdict)
		{
			using CodexPinRefusal::Reason;
			return verdict == PinVerdict::NoRecipe ? Reason::NoRecipe
				: verdict == PinVerdict::AlreadyPinned ? Reason::AlreadyPinned
				: verdict == PinVerdict::Full ? Reason::SlotsFull
				: Reason::None;
		}

		// Render thread. Pins are named by their saved key, which a rescan keeps.
		void PublishPinState()
		{
			PinState state;
			if (const auto catalogue = CodexRecipes::GetCatalogue())
			{
				for (const PinSlot& slot : g_pins)
				{
					const CodexRecipes::RecipeInfo* info = slot.nativeRecipe ? catalogue->Key(slot.recipeKey) : nullptr;
					if (info)
						state.products.push_back(info->output.uniqueItemName);
				}
			}
			state.freeSlot = HasFreePinSlot();

			std::lock_guard<std::mutex> lock(g_pinStateMutex);
			g_pinState = std::move(state);
		}

		// The item's shown name as the recipe list has it, or empty.
		std::string ItemDisplayName(const std::string& uniqueItemName)
		{
			const auto catalogue = CodexRecipes::GetCatalogue();
			if (!catalogue)
				return {};
			for (const CodexRecipes::RecipeInfo& recipe : catalogue->recipes)
			{
				if (recipe.output.uniqueItemName == uniqueItemName)
					return recipe.output.displayName;
				for (const CodexRecipes::RecipeItemRef& input : recipe.inputs)
					if (input.uniqueItemName == uniqueItemName)
						return input.displayName;
			}
			return {};
		}

		void ShowPinNote(std::string text)
		{
			if (!g_self || !g_self->hooks->UI || !g_noteWidget)
				return;

			{
				std::lock_guard<std::mutex> lock(g_noteMutex);
				g_noteAsked = std::move(text);
			}
			g_self->hooks->UI->SetWidgetVisible(g_noteWidget, true);
		}

		void LogPinRefused(CodexPinRefusal::Reason reason, const std::string& name)
		{
			LOG_INFO("CodexUI: pin refused: '%s' - %s.", CodexPinRefusal::ItemName(name).c_str(),
				CodexPinRefusal::LogReason(reason));
		}

		// A right-click pin, from a row or the game's tooltip key (`fromGame`). The
		// pins come back out first if tucked, so the player sees the result or the
		// refusal, and a refusal is logged once per click. A row's hover text
		// already says "already pinned" and "slots full", so from a row neither
		// gets the on-screen note as well.
		void RightClickPin(IModLoaderImGui* imgui, const std::string& uniqueItemName, void* recipe,
			bool fromGame, const std::string& shownName)
		{
			using CodexPinRefusal::Reason;

			const PinVerdict ask = JudgePin(uniqueItemName, recipe);
			Reason refused = RefusalOf(ask);

			if (ask != PinVerdict::NoRecipe && AnyPinned())
				UntuckNow();
			if (ask == PinVerdict::Pin)
			{
				PinRecipe(imgui, recipe);
				if (!IsPinned(recipe))
					refused = Reason::Failed;
			}
			if (refused == Reason::None)
				return;

			const std::string name = shownName.empty() ? ItemDisplayName(uniqueItemName) : shownName;
			LogPinRefused(refused, name);
			if (fromGame || refused == Reason::NoRecipe || refused == Reason::Failed)
				ShowPinNote(CodexPinRefusal::NoteText(refused, name, HeldPinsFillSlots(), AnyPinHeld()));
		}

		bool AnyPinHeld()
		{
			return !g_held.empty();
		}

		bool HeldPinsFillSlots()
		{
			return PinCount() == 0 && static_cast<int>(g_held.size()) >= kMaxPins;
		}

		// Held pins keep their slots.
		bool HasFreePinSlot()
		{
			const int index = PinCount();
			return index + static_cast<int>(g_held.size()) < kMaxPins && g_pins[index].widget;
		}

		bool AnyPinned()
		{
			for (const PinSlot& slot : g_pins)
			{
				if (slot.nativeRecipe)
					return true;
			}
			return false;
		}

		// The pins fill the slots from the first, so slot 0 is the lead and the
		// slots render (and so stack) in the order they were pinned.
		int PinCount()
		{
			int count = 0;
			while (count < kMaxPins && g_pins[count].nativeRecipe)
				++count;
			return count;
		}

		// Saves which recipes are pinned, in pin order, and which of them are
		// collapsed. Called when the set changes (a pin, an unpin, a collapse),
		// never per frame. Clear on the config page does
		// not change it (see OnConfigChanged).
		void CommitPinnedRecipes()
		{
			std::vector<std::string> keys, own;
			const int count = PinCount();
			for (int k = 0; k < count; ++k)
				keys.push_back(g_pins[k].recipeKey);
			for (const HeldPin& pin : g_held)
				own.push_back(pin.key);
			g_savedPins = CodexPinSet::ToSlots(CodexPinSet::Interleave(keys, own, g_held, kMaxPins), kMaxPins);
			for (int k = 0; k < kMaxPins; ++k)
				CodexConfig::Config::SetPinnedRecipe(k, g_savedPins[k].c_str());
			CommitPinCollapsed();
			// Keeps each held pin's spot in the slot its key was just saved in.
			if (!g_held.empty())
				CommitPinFreeAnchors();
		}

		// Saves which pins are collapsed, in pin order. A collapse or expand changes
		// only this, so it does not rewrite the recipe keys.
		void CommitPinCollapsed()
		{
			std::string up, own;
			const int count = PinCount();
			for (int k = 0; k < count; ++k)
				up += g_pins[k].collapsed ? '1' : '0';
			for (const HeldPin& pin : g_held)
				own += pin.collapsed ? '1' : '0';
			g_savedCollapsed = CodexPinSet::Interleave(up, own, g_held, kMaxPins);
			CodexConfig::Config::SetPinCollapsed(g_savedCollapsed.c_str());
		}

		// Reads the saved pins into g_savedPins. A start that finds them in the old
		// single value instead copies them to the slots once and empties the
		// old value.
		void LoadSavedPins()
		{
			g_pinsTucked.store(false, std::memory_order_relaxed);
			g_tuckRestore = CodexConfig::Config::GetPinsTucked();
			g_tuckSettleChecks = 0;

			char collapsed[kPinsBufferSize] = "";
			CodexConfig::Config::GetPinCollapsed(collapsed, sizeof(collapsed));
			g_savedCollapsed = collapsed;

			std::vector<std::string> slots(kMaxPins);
			for (int k = 0; k < kMaxPins; ++k)
			{
				char key[kPinKeyBufferSize];
				CodexConfig::Config::GetPinnedRecipe(k, key, sizeof(key));
				slots[k] = key;
			}

			char legacy[kLegacyPinnedRecipesBufferSize];
			CodexConfig::Config::GetLegacyPinnedRecipes(legacy, sizeof(legacy));

			bool migrated = false;
			g_savedPins = CodexPinSet::Migrate(slots, legacy, kMaxPins, migrated);
			if (migrated)
			{
				for (int k = 0; k < kMaxPins; ++k)
					CodexConfig::Config::SetPinnedRecipe(k, g_savedPins[k].c_str());
				CodexConfig::Config::ClearLegacyPinnedRecipes();
				LOG_INFO("CodexUI: moved %d saved pin(s) to the per-pin settings.",
					static_cast<int>(CodexPinSet::FromSlots(g_savedPins).size()));
			}
			else if (legacy[0] != 0)
			{
				// Slots that hold pins win; a leftover old value is stale.
				CodexConfig::Config::ClearLegacyPinnedRecipes();
			}

			// Every saved pin is held until a recipe list has it, so nothing saved
			// in the meantime can lose one.
			g_held.clear();
			const std::vector<std::string> keys = CodexPinSet::FromSlots(g_savedPins);
			for (size_t i = 0; i < keys.size(); ++i)
				g_held.push_back({ keys[i], i < g_savedCollapsed.size() && g_savedCollapsed[i] == '1' });
			TakeSavedSpots(g_pinSettings.freeAnchors, g_pinSettings.freeAnchors);
			PublishPinState();
		}

		CodexPinLayout::Params PinLayoutParams(IModLoaderImGui* imgui)
		{
			CodexPinLayout::Params params;
			imgui->GetDisplaySize(&g_displayW, &g_displayH);
			params.screenW = g_displayW;
			params.screenH = g_displayH;
			params.step = imgui->GetFrameHeightWithSpacing();
			params.frame = imgui->GetFrameHeight();
			params.edge = g_pinSettings.edge;
			params.cascade = g_pinSettings.cascade;
			params.gap = static_cast<float>(g_pinSettings.gap);
			params.center = g_pinSettings.center;
			return params;
		}

		// Asks for a pin's window to be put at `at`; applied by its next Begin.
		void RequestPinPos(PinSlot& slot, CodexPinLayout::Point at)
		{
			slot.hints.pivot_x = 0.0f;
			slot.hints.pivot_y = 0.0f;
			slot.hints.pos_cond = 0;
			slot.hints.pos_x = at.x;
			slot.hints.pos_y = at.y;
		}

		// Where a pin is, or is heading for while it glides.
		CodexPinLayout::Point PinSpot(const PinSlot& slot)
		{
			return slot.glide.active ? slot.glide.to : CodexPinLayout::Point{ slot.rect.x, slot.rect.y };
		}

		// Starts the short window in which pins whose spot changes glide to it.
		void ArmPinGlide()
		{
			g_pinGlideWindow = kPinGlideWindow;
		}

		// A drag is a move by hand: nothing eases, everything follows at once.
		// Pins still on their way are put at their targets.
		void CancelPinGlides()
		{
			g_pinGlideWindow = 0.0f;
			for (PinSlot& slot : g_pins)
			{
				if (!slot.glide.active)
					continue;
				RequestPinPos(slot, slot.glide.to);
				slot.glide.active = false;
			}
		}

		// Puts a pin the layout moves at `at`: straight away, or, for a short while
		// after a move was set off (ArmPinGlide), by easing there from where it is.
		// A glide already under way is only given its new target. A new pin takes
		// its first spot at once, and a pin being dragged never eases. `pending`
		// asks for the position whatever the window measured (an anchor or a drag
		// in progress, the followers every frame).
		void SetPinTarget(PinSlot& slot, CodexPinLayout::Point at, bool pending)
		{
			if (slot.glide.active)
			{
				slot.glide.to = at;
				return;
			}

			const CodexPinLayout::Point shown{ slot.rect.x, slot.rect.y };
			const bool moves = slot.rect.valid &&
				(std::fabs(at.x - shown.x) > kPinDragThreshold || std::fabs(at.y - shown.y) > kPinDragThreshold);
			if (moves && g_pinGlideWindow > 0.0f && !slot.fresh && !slot.dragging)
			{
				slot.glide = { true, shown, at, 0.0f };
				return;
			}

			slot.fresh = false;
			if (CodexPinLayout::LeadNeedsRequest(pending, at, shown, kPinDragThreshold))
				RequestPinPos(slot, at);
		}

		// Once a frame, from the first pin's render: the time since the last frame
		// and the end of the gliding window.
		void AdvancePinClock(IModLoaderImGui* imgui)
		{
			const double now = imgui->GetTime();
			g_pinDeltaTime = static_cast<float>(std::clamp(now - g_pinLastTime, 0.0, 0.1));
			g_pinLastTime = now;
			g_pinGlideWindow = (std::max)(0.0f, g_pinGlideWindow - g_pinDeltaTime);
		}

		// Hides the pins' windows while they are tucked into the layer arrow, and
		// shows them again where they were. A window that is not shown is not
		// rendered, so nothing of the pins is left on the menu and the layout
		// below stands still until they are back.
		void SetPinsHidden(bool hidden)
		{
			if (hidden)
				CancelPinGlides(); // each pin is put at the spot it is heading for
			g_pinGrab.pending = false;

			const int count = PinCount();
			for (int k = 0; k < count; ++k)
			{
				PinSlot& pin = g_pins[k];
				pin.dragging = false;
				// Back at its last spot, if no placement is already asked for.
				if (!hidden && pin.rect.valid && pin.hints.pos_x < 0.0f)
				{
					pin.hints.pos_x = pin.rect.x;
					pin.hints.pos_y = pin.rect.y;
				}
				if (g_self && g_self->hooks->UI && pin.widget)
					g_self->hooks->UI->SetWidgetVisible(pin.widget, !hidden);
			}
		}

		// Sets the player's tuck and saves it when it changes, so the pins come back
		// tucked (or out) at the next start. Never called per frame.
		void CommitPinsTucked(bool tucked)
		{
			const bool pending = g_tuckRestore;
			g_tuckRestore = false;
			if (g_pinsTucked.exchange(tucked, std::memory_order_relaxed) != tucked || (pending && !tucked))
				CodexConfig::Config::SetPinsTucked(tucked);
		}

		// Brings tucked pins straight back out and drops the player's tuck, for the
		// first pin after none, where a tuck would hide it, for the last unpinned,
		// and for a right-click pin, so its result or refusal is seen.
		void UntuckNow()
		{
			CommitPinsTucked(false);
			g_tuckEase = false;
			if (g_tuckT > 0.0f)
			{
				g_tuckT = 0.0f;
				SetPinsHidden(false);
			}
		}

		// The tuck key's presses since the last frame. Two undo each other, and with
		// no pins (or no arrow to tuck into) they are dropped.
		void ApplyTuckKey(int presses)
		{
			if (presses % 2 == 0 || PinCount() == 0 || !g_layerWidget)
				return;
			// A saved tuck still waiting for its pins counts as tucked.
			const bool tucked = !(g_pinsTucked.load(std::memory_order_relaxed) || g_tuckRestore);
			CommitPinsTucked(tucked);
			// Only when the pins have somewhere to go, so a tuck undone before it
			// moved leaves nothing to ease.
			g_tuckEase = tucked ? g_tuckT < 1.0f : g_tuckT > 0.0f;
		}

		// Advances every glide and asks for the window at its eased spot, once
		// the layout has set this frame's targets. Only the target is ever saved.
		void StepPinGlides()
		{
			for (PinSlot& slot : g_pins)
			{
				PinGlide& glide = slot.glide;
				if (!glide.active)
					continue;

				glide.elapsed += g_pinDeltaTime;
				// The first pin's request is applied by the next frame's Begin and the
				// others' by this frame's, so the first looks one frame ahead and they
				// arrive together.
				const float t = glide.elapsed + (&slot == &g_pins[0] ? g_pinDeltaTime : 0.0f);
				const bool done = t >= CodexPinLayout::kGlideSeconds;
				const CodexPinLayout::Point at = done ? glide.to : CodexPinLayout::GlideAt(glide.from, glide.to, t);
				RequestPinPos(slot, { std::round(at.x), std::round(at.y) });
				if (glide.elapsed >= CodexPinLayout::kGlideSeconds)
					glide.active = false;
			}
		}

		// Puts the lead pin at its anchor: where the player last dropped it
		// for the current arrangement, or else one step in from the configured
		// screen edge. Only requests the position - the slot's render applies
		// it once, after which the player's drag sticks.
		void AnchorLead(IModLoaderImGui* imgui, PinSlot& slot)
		{
			const CodexPinLayout::Params params = PinLayoutParams(imgui);
			g_pinAnchoredW = g_displayW;
			g_pinAnchoredH = g_displayH;
			g_pinAnchoredLeadW = slot.rect.w;
			g_pinReanchor = false;

			const CodexPinLayout::Size size{ slot.rect.w, slot.rect.h };
			const PinAnchor& anchor = g_pinSettings.anchors[g_pinSettings.cascade ? 1 : 0];
			const CodexPinLayout::Point at = anchor.set
				? CodexPinLayout::LeadFromFraction(params, size, anchor.x, anchor.y)
				: CodexPinLayout::DefaultLead(params, size);

			SetPinTarget(slot, at, true);
		}

		// Called from the lead's render, so the followers' hints are in place
		// before they begin in the same frame. Works out where every pin
		// belongs from the lead's position and each window's measured size
		// (CodexPinLayout::Arrange), keeps the lead on screen, and asks for the
		// followers' positions. Waits a frame for a new pin's size.
		void PlacePins(IModLoaderImGui* imgui, PinSlot& lead)
		{
			const int count = PinCount();
			CodexPinLayout::Size sizes[kMaxPins];
			for (int k = 0; k < count; ++k)
			{
				if (!g_pins[k].rect.valid)
					return;
				sizes[k] = { g_pins[k].rect.w, g_pins[k].rect.h };
			}

			// A requested move that has not been applied yet counts as the lead's
			// spot, and so does the spot a gliding lead is heading for. With
			// centering on, Arrange keeps the lead's spot across the edge (the
			// drag) and puts it where the group is centered along the edge.
			const bool moving = !lead.glide.active && lead.hints.pos_x >= 0.0f && lead.hints.pos_y >= 0.0f;
			CodexPinLayout::Point at[kMaxPins];
			CodexPinLayout::Arrange(PinLayoutParams(imgui), sizes, count,
				moving ? CodexPinLayout::Point{ lead.hints.pos_x, lead.hints.pos_y } : PinSpot(lead), at);

			SetPinTarget(lead, at[0], moving);
			for (int k = 1; k < count; ++k)
				SetPinTarget(g_pins[k], at[k], true);
		}

		// Ungrouped: remembers where pin `index` sits, as a screen fraction.
		void SetPinFreeAnchor(const CodexPinLayout::Params& params, int index, CodexPinLayout::Point at)
		{
			const CodexPinLayout::Point fraction = CodexPinLayout::ToFraction(params, at);
			g_pinSettings.freeAnchors[index] = { fraction.x, fraction.y, true };
		}

		// The PinLayout was changed: moves the pins to the closest equivalent of
		// where they were (CodexPinLayout::SwitchLead and SwitchAll). Grouped, that
		// is the lead's anchor, which the lead is then put back at; ungrouped,
		// every pin's own spot. The other arrangement's saved anchor is mirrored
		// along, or forgotten when it has no equivalent.
		void ApplyEdgeSwitch(const CodexPinLayout::Params& to)
		{
			if (!g_pinSwitchPending)
				return;

			const int count = PinCount();
			CodexPinLayout::Size sizes[kMaxPins];
			for (int k = 0; k < count; ++k)
			{
				if (!g_pins[k].rect.valid)
					return; // sizes are not known yet; tried again next frame
				sizes[k] = { g_pins[k].rect.w, g_pins[k].rect.h };
			}
			g_pinSwitchPending = false;
			if (count <= 0)
				return;

			CodexPinLayout::Params from = to;
			from.edge = g_pinSwitchFrom;
			const bool mirror = from.edge != PinEdge::Top && to.edge != PinEdge::Top;
			if (from.edge == to.edge)
				return;

			if (g_pinSettings.free)
			{
				CodexPinLayout::Point at[kMaxPins];
				for (int k = 0; k < count; ++k)
					at[k] = PinSpot(g_pins[k]);
				CodexPinLayout::SwitchAll(from, to, sizes, count, at);
				for (int k = 0; k < count; ++k)
				{
					SetPinFreeAnchor(to, k, at[k]);
					SetPinTarget(g_pins[k], at[k], true);
					g_pins[k].applyFree = false;
				}
				CommitPinFreeAnchors();
				g_pinApplyFree = false;
				// Placed again as if just pinned: nobody's hand has placed them.
				if (!mirror)
					g_pinHandPlaced = false;
			}
			else
			{
				const bool cascade = g_pinSettings.cascade;
				const CodexPinLayout::Point lead = CodexPinLayout::SwitchLead(from, to, sizes, count, PinSpot(g_pins[0]));
				const CodexPinLayout::Point fraction = CodexPinLayout::ToFraction(to, lead);
				g_pinSettings.anchors[cascade ? 1 : 0] = { fraction.x, fraction.y, true };
				WritePinAnchor(cascade, g_pinSettings.anchors[cascade ? 1 : 0]);

				PinAnchor& other = g_pinSettings.anchors[cascade ? 0 : 1];
				if (other.set)
				{
					CodexPinLayout::MirrorSpot(other, mirror, sizes[0].w / to.screenW);
					WritePinAnchor(!cascade, other);
				}
				g_pinReanchor = true;
			}
			// Held pins have no window to move: only their saved spot.
			if (!g_held.empty())
			{
				for (HeldPin& pin : g_held)
					CodexPinLayout::MirrorSpot(pin.spot, mirror, sizes[0].w / to.screenW);
				CommitPinFreeAnchors();
			}
			ArmPinGlide();
		}

		// The PinLayout was changed while no pin was up (nothing to measure): the
		// saved spots are mirrored with the last known lead width, or forgotten
		// when the new edge has no equivalent. Done at once when pins are held,
		// else when the next pin is pinned.
		void SwitchSpotsWithoutPins()
		{
			g_pinSwitchPending = false;
			if (g_pinSwitchFrom == g_pinSettings.edge)
				return;

			const bool mirror = g_pinSwitchFrom != PinEdge::Top && g_pinSettings.edge != PinEdge::Top;
			if (!mirror)
				g_pinHandPlaced = false;
			const float width = g_displayW > 0.0f ? g_pinAnchoredLeadW / g_displayW : 0.0f;
			auto move = [&](PinAnchor& anchor) { CodexPinLayout::MirrorSpot(anchor, mirror, width); };
			for (int arrangement = 0; arrangement < 2; ++arrangement)
			{
				move(g_pinSettings.anchors[arrangement]);
				WritePinAnchor(arrangement == 1, g_pinSettings.anchors[arrangement]);
			}
			for (PinAnchor& anchor : g_pinSettings.freeAnchors)
				move(anchor);
			for (HeldPin& pin : g_held)
				move(pin.spot);
			CommitPinFreeAnchors();
		}

		// Ungrouped, first pin's render. Acts on a changed grouping, hand-edited
		// or cleared spots and a new screen size before any pin begins, so the
		// requests are in place for all of them in the same frame.
		void UpdatePinGrouping(IModLoaderImGui* imgui)
		{
			const int count = PinCount();
			const CodexPinLayout::Params params = PinLayoutParams(imgui);

			if (g_pinModeChanged)
			{
				g_pinModeChanged = false;
				if (g_pinSettings.free)
				{
					// Grouped to ungrouped: each pin keeps the spot it has.
					for (int k = 0; k < count; ++k)
					{
						if (g_pins[k].rect.valid)
							SetPinFreeAnchor(params, k, PinSpot(g_pins[k]));
						else
							g_pins[k].placePending = g_pins[k].placeWait = true;
						g_pins[k].applyFree = false;
					}
					CommitPinFreeAnchors();
					g_pinHandPlaced = g_pinHandPlaced || g_pinSettings.anchors[g_pinSettings.cascade ? 1 : 0].set;
				}
				else if (count > 0 && g_pins[0].rect.valid)
				{
					// Ungrouped to grouped: the lead stays where it is, as the
					// arrangement's anchor, and the rest snap back under it (PlacePins).
					const bool cascade = g_pinSettings.cascade;
					const CodexPinLayout::Point fraction = CodexPinLayout::ToFraction(params, PinSpot(g_pins[0]));
					g_pinSettings.anchors[cascade ? 1 : 0] = { fraction.x, fraction.y, true };
					WritePinAnchor(cascade, g_pinSettings.anchors[cascade ? 1 : 0]);
				}
			}

			ApplyEdgeSwitch(params);

			if (!g_pinSettings.free)
			{
				// Edits to the ungrouped spots made meanwhile do not move pins that
				// are about to keep the spots they have.
				g_pinApplyFree = g_pinRespawn = false;
				return;
			}

			// The screen size is tracked here too, so a switch back to grouped
			// does not take it for a change and move the lead.
			const bool resized = g_displayW != g_pinAnchoredW || g_displayH != g_pinAnchoredH;
			g_pinAnchoredW = g_displayW;
			g_pinAnchoredH = g_displayH;
			g_pinAnchoredLeadW = g_pins[0].rect.w;
			g_pinReanchor = false;

			if (g_pinRespawn)
			{
				g_pinRespawn = false;
				CodexPinLayout::Size sizes[kMaxPins];
				CodexPinLayout::Point at[kMaxPins];
				bool known = true;
				for (int k = 0; k < count; ++k)
				{
					known = known && g_pins[k].rect.valid;
					sizes[k] = { g_pins[k].rect.w, g_pins[k].rect.h };
				}
				if (known)
				{
					CodexPinLayout::SpawnAll(params, sizes, count, at);
					for (int k = 0; k < count; ++k)
					{
						SetPinFreeAnchor(params, k, at[k]);
						SetPinTarget(g_pins[k], at[k], true);
						g_pins[k].placePending = false;
						g_pins[k].applyFree = false;
					}
					CommitPinFreeAnchors();
				}
				else
					g_pinRespawn = true;
			}
			else if (g_pinApplyFree || resized)
			{
				g_pinApplyFree = false;
				for (int k = 0; k < count; ++k)
					g_pins[k].applyFree = true;
			}
		}

		// Ungrouped, every pin's render: puts a new pin where PlaceNew says,
		// puts a pin back at its saved spot, or keeps one that was resized
		// (the Codex opening shows the buttons) on screen.
		void PlaceFreePin(IModLoaderImGui* imgui, int index, PinSlot& slot)
		{
			if (!slot.rect.valid)
				return;

			const CodexPinLayout::Params params = PinLayoutParams(imgui);
			const CodexPinLayout::Size size{ slot.rect.w, slot.rect.h };

			// A window's first render still measures an empty window (or the last
			// recipe's): its own size is there from the second.
			if (slot.placePending && slot.placeWait)
			{
				slot.placeWait = false;
				return;
			}

			if (slot.placePending)
			{
				slot.placePending = false;
				slot.applyFree = false;
				CodexPinLayout::Point at;
				const PinAnchor& saved = g_pinSettings.freeAnchors[index];
				if (slot.restoring)
				{
					// A saved pin goes back to the spot it was left at, which is
					// already saved.
					slot.restoring = false;
					if (saved.set)
					{
						slot.fresh = false;
						RequestPinPos(slot, CodexPinLayout::LeadFromFraction(params, size, saved.x, saved.y));
						return;
					}
				}
				if (index == 0)
				{
					at = saved.set ? CodexPinLayout::LeadFromFraction(params, size, saved.x, saved.y)
								   : CodexPinLayout::DefaultLead(params, size);
				}
				else
				{
					CodexPinLayout::Size sizes[kMaxPins];
					CodexPinLayout::Point spots[kMaxPins];
					for (int k = 0; k < index; ++k)
					{
						sizes[k] = { g_pins[k].rect.w, g_pins[k].rect.h };
						spots[k] = { g_pins[k].rect.x, g_pins[k].rect.y };
					}
					at = CodexPinLayout::PlaceNew(params, sizes, spots, index, size);
				}
				SetPinFreeAnchor(params, index, at);
				RequestPinPos(slot, at);
				CommitPinFreeAnchors();

				// With centering on, pins nobody placed by hand are placed again as
				// a group, this one included, so the group stays centered.
				slot.fresh = params.center && !g_pinHandPlaced;
				if (slot.fresh)
					g_pinRespawn = true;
			}
			else if (slot.applyFree)
			{
				slot.applyFree = false;
				const PinAnchor& saved = g_pinSettings.freeAnchors[index];
				if (saved.set)
					SetPinTarget(slot, CodexPinLayout::LeadFromFraction(params, size, saved.x, saved.y), true);
			}
			else if (!slot.dragging)
			{
				const CodexPinLayout::Point at = CodexPinLayout::ClampToScreen(params, size, { slot.rect.x, slot.rect.y });
				if (CodexPinLayout::LeadNeedsRequest(false, at, { slot.rect.x, slot.rect.y }, kPinDragThreshold))
					RequestPinPos(slot, at);
			}
		}

		// Puts the pins back on the configured edge: forgets where the lead
		// was dropped for the current arrangement.
		void ArrangePins(IModLoaderImGui* imgui)
		{
			ArmPinGlide();
			if (g_pinSettings.free)
			{
				g_pinRespawn = true;
				g_pinHandPlaced = false;
				return;
			}

			const bool cascade = g_pinSettings.cascade;
			g_pinSettings.anchors[cascade ? 1 : 0] = PinAnchor{};
			WritePinAnchor(cascade, g_pinSettings.anchors[cascade ? 1 : 0]);

			if (PinCount() > 0)
				AnchorLead(imgui, g_pins[0]);
		}

		// Names the window of slot `index` after the recipe in it; the part
		// after ### is the window's id, so the slot keeps its window.
		void TitleSlot(int index, const char* displayName)
		{
			snprintf(g_pins[index].title, sizeof(g_pins[index].title), "%s###CodexPin%d", displayName, index);
		}

		// A pin collapses by easing its window's height down to the title bar, the
		// content clipped by the window; open, the window sizes itself to its
		// content as before. A height asked for overrides the window's auto-fit on
		// that axis only, so its width still sizes itself. The height is asked for
		// here and applied by the window's next Begin.
		void SizeForCollapse(IModLoaderImGui* imgui, PinSlot& slot)
		{
			slot.sizedFixed = slot.collapsed || slot.collapseT < 1.0f;
			if (!slot.sizedFixed)
			{
				slot.hints.width = 0.0f;
				slot.hints.height = 0.0f;
				slot.hints.size_cond = 0;
				return;
			}

			const float bar = imgui->GetFrameHeight();
			const float ease = CodexPinLayout::CollapseEase(slot.collapseT);
			slot.hints.width = 0.0f; // sizes itself to its content
			// A window is never shorter than its title bar, so a collapsed card asks
			// for less than that and ImGui keeps exactly the title bar. ImGui also
			// draws a line under the title bar (FrameBorderSize); a height of our own
			// estimate that came out taller put the window's bottom border below it,
			// as a second line.
			slot.hints.height = slot.collapsed && slot.collapseT <= 0.0f
				? 1.0f
				: bar + ((std::max)(slot.fullH, bar) - bar) * ease;
			slot.hints.size_cond = PluginCond_Always;
		}

		// Called from the pin's own render, once a frame: measures the whole card
		// and moves the ease on.
		void StepCollapse(IModLoaderImGui* imgui, PinSlot& slot, float winH)
		{
			if (slot.sizedFixed)
				imgui->SetScrollY(0.0f); // the clipped content stays at its top
			if (winH > 0.0f)
			{
				if (!slot.sizedFixed)
					slot.fullH = winH;
				else if (imgui->GetScrollMaxY() > 0.0f)
					slot.fullH = winH + imgui->GetScrollMaxY(); // what the clipped content still needs
			}

			const float goal = slot.collapsed ? 0.0f : 1.0f;
			const float step = g_pinDeltaTime / kCollapseSeconds;
			if (slot.collapseT < goal)
				slot.collapseT = (std::min)(goal, slot.collapseT + step);
			else if (slot.collapseT > goal)
				slot.collapseT = (std::max)(goal, slot.collapseT - step);

			SizeForCollapse(imgui, slot);
		}

		// A pin's collapse state for a pin just made: open, and nothing measured.
		void ResetCollapse(PinSlot& slot)
		{
			slot.collapsed = false;
			slot.collapseT = 1.0f;
			slot.fullH = 0.0f;
			slot.sizedFixed = false;
			slot.hints.width = 0.0f;
			slot.hints.height = 0.0f;
			slot.hints.size_cond = 0;
		}

		bool AllPinsCollapsed()
		{
			const int count = PinCount();
			for (int k = 0; k < count; ++k)
			{
				if (!g_pins[k].collapsed)
					return false;
			}
			return count > 0;
		}

		// Pins a recipe in the next free slot. `restoring` is a pin coming back
		// from the saved set: it is not saved again, nothing glides for it, and
		// ungrouped it returns to its saved spot.
		void PinRecipe(IModLoaderImGui* imgui, void* nativeRecipe, bool restoring)
		{
			if (!nativeRecipe || IsPinned(nativeRecipe))
				return;

			const auto info = CodexRecipes::FindByNativeRecipe(nativeRecipe);
			if (!info)
				return;

			// Pinned by the player while still held: this is that pin.
			if (!restoring)
				std::erase_if(g_held, [&](const HeldPin& pin) { return CodexSearchRows::SameName(pin.key, info->key); });

			const int index = PinCount();
			if (index + static_cast<int>(g_held.size()) >= kMaxPins || !g_pins[index].widget)
			{
				PublishPinState(); // a held pin may just have been dropped
				return;
			}

			// The first pin starts out; one added to tucked pins is tucked with them.
			if (index == 0 && !restoring)
				UntuckNow();
			PinSlot& slot = g_pins[index];
			slot.nativeRecipe = nativeRecipe;
			slot.recipeKey = info->key;
			slot.restoring = restoring && g_pinSettings.free;
			ResetCollapse(slot);
			TitleSlot(index, info->displayName.c_str());

			// Nothing to move yet: changes made while no pin was up are already in effect.
			if (index == 0)
			{
				g_pinModeChanged = g_pinApplyFree = g_pinRespawn = false;
				if (g_pinSwitchPending)
					SwitchSpotsWithoutPins();
			}

			// The pins already up ease aside for it; it takes its spot at once.
			slot.fresh = true;
			slot.glide.active = false;
			if (!restoring)
				ArmPinGlide();

			if (g_pinSettings.free)
			{
				// Placed once its window has a size.
				slot.placePending = slot.placeWait = true;
				slot.applyFree = false;
			}
			else if (index == 0)
				AnchorLead(imgui, slot);

			if (g_self && g_self->hooks->UI)
				g_self->hooks->UI->SetWidgetVisible(slot.widget, g_tuckT <= 0.0f);
			if (restoring && g_tuckRestore)
				slot.hints.extra_window_flags |= kPinUnseenFlags;

			if (!restoring)
				CommitPinnedRecipes();
			PublishPinState();
		}

		// Puts back the held pins the recipe list has, in saved order, after any
		// already up. The others stay held and saved.
		void RestorePinnedRecipes(IModLoaderImGui* imgui)
		{
			const std::shared_ptr<const CodexRecipes::Catalogue> catalogue = CodexRecipes::GetCatalogue();
			if (!catalogue || g_held.empty())
				return;

			const int up = PinCount();
			// A changed pin edge moves the saved spots while they are all still held.
			if (up == 0 && g_pinSwitchPending)
				SwitchSpotsWithoutPins();
			const std::vector<HeldPin> back = CodexPinSet::Revive(g_held, up,
				[&](const HeldPin& pin) { return catalogue->Key(pin.key) != nullptr; });
			for (const HeldPin& saved : back)
			{
				const int at = PinCount();
				PinRecipe(imgui, catalogue->Key(saved.key)->nativeRecipe, true);
				if (PinCount() == at)
				{
					CodexPinSet::Rehold(g_held, saved, at);
					continue;
				}
				g_pinSettings.freeAnchors[at] = saved.spot;

				// Back as it was left: a collapsed pin starts as its title bar.
				if (saved.collapsed)
				{
					PinSlot& pin = g_pins[at];
					pin.collapsed = true;
					pin.collapseT = 0.0f;
					SizeForCollapse(imgui, pin);
				}
			}

			for (const HeldPin& pin : g_held)
				LOG_INFO("CodexUI: saved pin '%s' matches no recipe; kept.", pin.key.c_str());
			LOG_INFO("CodexUI: restored %d saved pin(s), %d kept without a window.",
				PinCount() - up, static_cast<int>(g_held.size()));

			// Pins that came back behind others changed the saved order.
			if (up > 0 && !back.empty())
			{
				CommitPinnedRecipes();
				CommitPinFreeAnchors();
			}
			PublishPinState();
		}

		// Unpins a slot and closes the gap: each later pin moves up a slot, so
		// the slots stay in the order the recipes were pinned and the first is
		// always the lead. The next pin along becomes the lead and takes the
		// anchor.
		void UnpinSlot(int index, bool persist = true)
		{
			const int count = PinCount();
			if (index >= count)
				return;
			if (count == 1)
				UntuckNow();
			CodexPinSet::Unpinned(g_held, index);
			for (int k = index; k + 1 < count; ++k)
			{
				g_pins[k].nativeRecipe = g_pins[k + 1].nativeRecipe;
				g_pins[k].recipeKey = g_pins[k + 1].recipeKey;
				g_pins[k].rect = g_pins[k + 1].rect;
				g_pins[k].dragging = false;
				g_pins[k].placePending = g_pins[k + 1].placePending;
				g_pins[k].placeWait = g_pins[k + 1].placeWait;
				g_pins[k].fresh = g_pins[k + 1].fresh;
				g_pins[k].restoring = g_pins[k + 1].restoring;
				g_pins[k].collapsed = g_pins[k + 1].collapsed;
				g_pins[k].collapseT = g_pins[k + 1].collapseT;
				g_pins[k].fullH = g_pins[k + 1].fullH;
				g_pins[k].sizedFixed = g_pins[k + 1].sizedFixed;
				g_pins[k].hints.width = g_pins[k + 1].hints.width;
				g_pins[k].hints.height = g_pins[k + 1].hints.height;
				g_pins[k].hints.size_cond = g_pins[k + 1].hints.size_cond;
				g_pins[k].hints.extra_window_flags = g_pins[k + 1].hints.extra_window_flags;
				g_pins[k].glide.active = false;
				if (g_pinSettings.free)
				{
					// This slot's window moves to the next pin's spot.
					g_pins[k].applyFree = true;
					g_pinSettings.freeAnchors[k] = g_pinSettings.freeAnchors[k + 1];
				}
				if (const auto info = CodexRecipes::FindByNativeRecipe(g_pins[k].nativeRecipe))
					TitleSlot(k, info->displayName.c_str());
				else
					TitleSlot(k, "Pinned Recipe");
			}

			if (index == 0)
				g_pinReanchor = true;

			PinSlot& last = g_pins[count - 1];
			last.nativeRecipe = nullptr;
			last.recipeKey.clear();
			last.restoring = false;
			ResetCollapse(last);
			last.rect = PinRect{};
			last.dragging = false;
			last.placePending = false;
			last.placeWait = false;
			last.applyFree = false;
			last.fresh = false;
			last.glide.active = false;
			ArmPinGlide();
			if (g_pinSettings.free && count > 1)
			{
				// The first pin's spot stays: the next first pin comes back to it.
				g_pinSettings.freeAnchors[count - 1] = PinAnchor{};
				if (persist)
					CommitPinFreeAnchors();

				// With centering on, the pins left that nobody placed by hand are
				// placed again as a group.
				if (g_pinSettings.center && !g_pinHandPlaced)
					g_pinRespawn = true;
			}
			if (g_self && g_self->hooks->UI && last.widget)
				g_self->hooks->UI->SetWidgetVisible(last.widget, false);
			if (count == 1)
				SetPinLayerArrowShown(false);
			if (persist)
				CommitPinnedRecipes();
			PublishPinState();
		}

		// Follows a drag of a pin's window and, once, when a drag that moved it
		// ends, saves its position: as the current arrangement's anchor for the
		// lead, or as the pin's own spot when ungrouped.
		void SaveDraggedPin(IModLoaderImGui* imgui, int index, PinSlot& slot)
		{
			float posX = 0.0f, posY = 0.0f;
			imgui->GetWindowPos(&posX, &posY);

			const bool pressed = imgui->IsMouseClicked(0, false);
			if (pressed && imgui->IsWindowHovered(0) && !imgui->IsAnyItemHovered())
			{
				slot.dragging = true;
				CancelPinGlides();
				slot.dragFromX = posX;
				slot.dragFromY = posY;
				imgui->GetMousePos(&slot.grabX, &slot.grabY);
				slot.grabX -= posX;
				slot.grabY -= posY;
			}
			else if (slot.dragging && imgui->IsMouseDown(0) && !pressed)
			{
				// ImGui moves a dragged window to the mouse before Begin, so past an
				// edge it would flick off screen and back on alternate frames. Ask for
				// the clamped spot every frame instead; the request is applied in Begin.
				float mouseX = 0.0f, mouseY = 0.0f;
				imgui->GetMousePos(&mouseX, &mouseY);
				const CodexPinLayout::Point at = CodexPinLayout::ClampToScreen(PinLayoutParams(imgui),
					{ slot.rect.w, slot.rect.h }, { mouseX - slot.grabX, mouseY - slot.grabY });
				slot.hints.pivot_x = 0.0f;
				slot.hints.pivot_y = 0.0f;
				slot.hints.pos_cond = 0;
				slot.hints.pos_x = at.x;
				slot.hints.pos_y = at.y;
			}
			else if (slot.dragging)
			{
				// The button is up, or a new press began elsewhere: either way this
				// drag is over, and only a press on this window starts another.
				slot.dragging = false;
				if (std::fabs(posX - slot.dragFromX) > kPinDragThreshold || std::fabs(posY - slot.dragFromY) > kPinDragThreshold)
				{
					// Clamped so a pin dropped partly off the screen is still restored.
					const CodexPinLayout::Params params = PinLayoutParams(imgui);
					if (g_pinSettings.free)
					{
						SetPinFreeAnchor(params, index, { posX, posY });
						CommitPinFreeAnchors();
						g_pinHandPlaced = true;
					}
					else
					{
						const bool cascade = g_pinSettings.cascade;
						const CodexPinLayout::Point fraction = CodexPinLayout::ToFraction(params, { posX, posY });
						g_pinSettings.anchors[cascade ? 1 : 0] = { fraction.x, fraction.y, true };
						WritePinAnchor(cascade, g_pinSettings.anchors[cascade ? 1 : 0]);
					}
				}
			}
		}

		// The first pin's render: takes up a drag that was started on another
		// pin (g_pinGrab), as if the first pin had been pressed where the mouse
		// went down, so it follows the mouse like a drag of the first pin.
		void GrabLeadFromFollower(IModLoaderImGui* imgui, PinSlot& lead)
		{
			if (!g_pinGrab.pending)
				return;
			g_pinGrab.pending = false;
			if (!imgui->IsMouseDown(0))
				return;

			float posX = 0.0f, posY = 0.0f;
			imgui->GetWindowPos(&posX, &posY);
			CancelPinGlides();
			lead.dragging = true;
			lead.dragFromX = posX;
			lead.dragFromY = posY;
			lead.grabX = g_pinGrab.mouseX - posX;
			lead.grabY = g_pinGrab.mouseY - posY;
		}

		// ImGui's ImGuiCol_ indices for the close button's colors.
		constexpr int kColText          = 0;
		constexpr int kColWindowBg      = 2;
		constexpr int kColBorder        = 5;
		constexpr int kColButtonHovered = 22;
		constexpr int kColButtonActive  = 23;

		// By the cursor, where the click was, inside the screen edges. Drawn on the
		// foreground list so it shows over a game menu and takes no input.
		void RenderPinNote(IModLoaderImGui* imgui)
		{
			const bool on = CodexFields::RecipeCodex.On();
			{
				std::lock_guard<std::mutex> lock(g_noteMutex);
				if (on && !g_noteAsked.empty())
				{
					g_noteText = std::move(g_noteAsked);
					g_noteStart = imgui->GetTime();
					imgui->GetMousePos(&g_noteX, &g_noteY);
				}
				g_noteAsked.clear();
			}

			const float alpha = on && !g_noteText.empty()
				? CodexPinRefusal::NoteAlpha(imgui->GetTime() - g_noteStart) : 0.0f;
			if (alpha <= 0.0f)
			{
				g_noteText.clear();
				if (g_self && g_self->hooks->UI && g_noteWidget)
				{
					g_self->hooks->UI->SetWidgetVisible(g_noteWidget, false);
					// Looked at after the hide: a note asked for meanwhile shows it again.
					std::lock_guard<std::mutex> lock(g_noteMutex);
					if (!g_noteAsked.empty())
						g_self->hooks->UI->SetWidgetVisible(g_noteWidget, true);
				}
				return;
			}

			float screenW = 0.0f, screenH = 0.0f;
			imgui->GetDisplaySize(&screenW, &screenH);
			const float font = imgui->GetFontSize();
			const float pad = font * 0.5f;
			const auto width = [imgui](const std::string& text)
			{
				float w = 0.0f, h = 0.0f;
				imgui->CalcTextSize(text.c_str(), &w, &h, false, -1.0f);
				return w;
			};
			const auto lines = CodexPinRefusal::WrapWords(g_noteText,
				(std::min)(font * 28.0f, screenW - pad * 2.0f), width);

			float textW = 0.0f;
			for (const std::string& line : lines)
				textW = (std::max)(textW, width(line));
			const float lineH = imgui->GetTextLineHeight();
			const float w = textW + pad * 2.0f;
			const float h = lineH * static_cast<float>(lines.size()) + pad * 2.0f;
			// Below and right of the cursor, clear of the pointer itself.
			const float x = (std::max)(0.0f, (std::min)(g_noteX + font, screenW - w));
			const float y = (std::max)(0.0f, (std::min)(g_noteY + font * 1.5f, screenH - h));

			const PluginDrawList dl = imgui->GetForegroundDrawList();
			imgui->DL_AddRectFilled(dl, x, y, x + w, y + h, imgui->GetColorU32FromCol(kColWindowBg, alpha), 0.0f, 0);
			imgui->DL_AddRect(dl, x, y, x + w, y + h, imgui->GetColorU32FromCol(kColBorder, alpha), 0.0f, 0, 1.0f);
			const unsigned int ink = imgui->GetColorU32FromCol(kColText, alpha);
			for (size_t i = 0; i < lines.size(); ++i)
				imgui->DL_AddText(dl, x + pad, y + pad + lineH * static_cast<float>(i), ink, lines[i].c_str());
		}

		// Where a pinned window's title bar holds its buttons: the first ends at
		// `right`, where ImGui puts a window's own close button (widget windows are
		// begun without p_open, so they have none), the next one to its left. Each
		// is a square of the font size, FramePadding.y from the top of the bar, so
		// it is centred in the bar's height.
		struct TitleButtonBox
		{
			float minX, minY, maxX, maxY;
		};

		TitleButtonBox TitleButtonAt(IModLoaderImGui* imgui, float right, int fromRight)
		{
			float winX = 0.0f, winY = 0.0f;
			imgui->GetWindowPos(&winX, &winY);

			const float size = imgui->GetFontSize();
			const float pad  = (imgui->GetFrameHeight() - size) * 0.5f;
			const float maxX = right - static_cast<float>(fromRight) * (size + pad);
			const float minY = winY + pad;
			return { maxX - size, minY, maxX, minY + size };
		}

		enum class TitleGlyph { Close, Collapse, Expand, Minimize };

		// The title buttons' glyphs, from the loader's Material Icons font (see its
		// MaterialIcons.md for the codepoints).
		constexpr const char* kIconClose    = "\xEE\x97\x8D"; // U+E5CD close
		constexpr const char* kIconCollapse = "\xEE\xA4\xB1"; // U+E931 minimize
		constexpr const char* kIconExpand   = "\xEE\x97\x8F"; // U+E5CF expand_more
		constexpr const char* kIconMinimize = "\xEE\x85\x9B"; // U+E15B remove, a bar at mid height

		// Draws an icon with its em box centred on (cx, cy). The loader centres the
		// glyph itself through the icon font's GlyphOffset (1.23.0 and later).
		void DrawIconCentred(IModLoaderImGui* imgui, PluginDrawList dl, const char* icon, float cx, float cy)
		{
			const float size = imgui->GetFontSize();
			float iconW = 0.0f, iconH = 0.0f;
			imgui->CalcTextSize(icon, &iconW, &iconH, false, -1.0f);
			imgui->DL_AddText(dl, cx - iconW * 0.5f, cy - size * 0.5f, imgui->GetColorU32FromCol(kColText, 1.0f), icon);
		}

		// One button of a window's title bar: an item of its own, like
		// ImGui's close button, so ImGui hovers it instead of the title bar behind
		// it (no move cursor, and a press or drag on it never moves the window),
		// and it takes the same hover and held colors. True when it is clicked.
		// A caller drawing on ImGui's own title bar (a pin) first pushes a clip rect
		// over it, because ImGui leaves an item outside the clip rect out of
		// hit-testing. The loader's title bar is inside the window's clip rect.
		bool RenderTitleButton(IModLoaderImGui* imgui, const TitleButtonBox& box, const char* id, TitleGlyph glyph, const char* tooltip)
		{
			imgui->SetCursorScreenPos(box.minX, box.minY);
			const bool clicked = imgui->InvisibleButton(id, box.maxX - box.minX, box.maxY - box.minY);
			const bool hovered = imgui->IsItemHovered();
			const bool held = imgui->IsItemActive();

			PluginDrawList dl = imgui->GetWindowDrawList();
			if (hovered || held)
				imgui->DL_AddRectFilled(dl, box.minX, box.minY, box.maxX, box.maxY,
					imgui->GetColorU32FromCol(held ? kColButtonActive : kColButtonHovered, 1.0f), 0.0f, 0);
			const char* icon = glyph == TitleGlyph::Close ? kIconClose
				: glyph == TitleGlyph::Collapse ? kIconCollapse
				: glyph == TitleGlyph::Minimize ? kIconMinimize : kIconExpand;
			DrawIconCentred(imgui, dl, icon, (box.minX + box.maxX) * 0.5f, (box.minY + box.maxY) * 0.5f);
			if (hovered)
				imgui->SetTooltip(tooltip);
			return clicked;
		}

		// The Codex window's collapse button, on the title bar the loader draws.
		// A collapsed window stays open: Escape and the Codex key still close it.
		void RenderDetailTitleBar(IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On() || !g_self || !g_self->hooks->UI)
				return;

			TrackDetailPanel(imgui);

			const bool collapsed = g_self->hooks->UI->IsPanelCollapsed(g_detailPanel);
			// The loader's last item here is a spacer as large as the title text,
			// which sets the button's size, and the same line puts it level with it.
			float titleW = 0.0f, titleH = 0.0f;
			imgui->GetItemRectSize(&titleW, &titleH);
			imgui->SameLine(0.0f, -1.0f);

			imgui->SetWindowFontScale(titleH / imgui->GetFontSize());
			float x = 0.0f, y = 0.0f;
			imgui->GetCursorScreenPos(&x, &y);
			const TitleButtonBox box{ x, y, x + titleH, y + titleH };
			if (RenderTitleButton(imgui, box, "##Codex_Collapse",
				collapsed ? TitleGlyph::Expand : TitleGlyph::Minimize, collapsed ? "Expand" : "Collapse"))
				g_self->hooks->UI->SetPanelCollapsed(g_detailPanel, !collapsed);
			imgui->SetWindowFontScale(1.0f);
		}

		// The word "all" in the title bar's own text, just left of the buttons:
		// shown while Ctrl is held, when the buttons act on every pin.
		void RenderTitleAll(IModLoaderImGui* imgui, const TitleButtonBox& collapse)
		{
			const float pad = (imgui->GetFrameHeight() - imgui->GetFontSize()) * 0.5f;
			float textW = 0.0f, textH = 0.0f;
			imgui->CalcTextSize("all", &textW, &textH, false, -1.0f);
			imgui->DL_AddText(imgui->GetWindowDrawList(), collapse.minX - pad - textW, collapse.minY,
				imgui->GetColorU32FromCol(kColText, 1.0f), "all");
		}

		// Whether Ctrl is held, which makes a pin's title buttons act on every pin.
		bool CtrlHeld()
		{
			IPluginHooks* hooks = GetHooks();
			if (!hooks || !hooks->Input || !hooks->Input->IsKeyHeld)
				return false;
			return hooks->Input->IsKeyHeld("LeftControl") || hooks->Input->IsKeyHeld("RightControl");
		}

		struct TitleClicks
		{
			bool close = false;
			bool collapse = false;
		};

		// The collapse and close buttons of a pinned window's title bar, ending at
		// `right`, with "all" before them while Ctrl is held.
		TitleClicks RenderTitleButtons(IModLoaderImGui* imgui, const PinSlot& slot, bool ctrl, float right)
		{
			float winX = 0.0f, winY = 0.0f, winW = 0.0f, winH = 0.0f;
			imgui->GetWindowPos(&winX, &winY);
			imgui->GetWindowSize(&winW, &winH);

			// The window's draw list is clipped to the content area, below the
			// title bar.
			imgui->PushClipRect(winX, winY, winX + winW, winY + winH, false);
			const TitleButtonBox collapseBox = TitleButtonAt(imgui, right, 1);
			if (ctrl)
				RenderTitleAll(imgui, collapseBox);

			TitleClicks clicks;
			// The button shows what a click does: with Ctrl, to every pin.
			const bool expands = ctrl ? AllPinsCollapsed() : slot.collapsed;
			const char* collapseTip = ctrl ? (expands ? "Expand all pins" : "Collapse all pins")
				: (expands ? "Expand this recipe." : "Collapse this recipe.");
			clicks.collapse = RenderTitleButton(imgui, collapseBox, "##CodexPinCollapse",
				expands ? TitleGlyph::Expand : TitleGlyph::Collapse, collapseTip);
			clicks.close = RenderTitleButton(imgui, TitleButtonAt(imgui, right, 0), "##CodexPinClose",
				TitleGlyph::Close, ctrl ? "Close all pins" : "Unpin this recipe.");
			imgui->PopClipRect();
			return clicks;
		}

		// What a click on the title bar's buttons does: close or collapse this pin,
		// or with Ctrl held every pin. Ctrl on collapse opens them all again when
		// they are all collapsed already.
		void ActOnTitleClicks(int index, const TitleClicks& clicks, bool ctrl)
		{
			if (clicks.collapse)
			{
				// The press that hit the button is not the start of a drag of the card.
				for (PinSlot& pin : g_pins)
					pin.dragging = false;
				g_pinGrab.pending = false;

				const bool collapse = ctrl ? !AllPinsCollapsed() : !g_pins[index].collapsed;
				const int count = PinCount();
				for (int k = 0; k < count; ++k)
				{
					if (!ctrl && k != index)
						continue;
					g_pins[k].collapsed = collapse;
					// Held from the next Begin on, so the wheel cannot scroll it while it shrinks.
					if (collapse)
						g_pins[k].hints.extra_window_flags |= kPinHeldFlags;
				}
				CommitPinCollapsed();
			}

			if (!clicks.close)
				return;
			if (!ctrl)
			{
				UnpinSlot(index);
				return;
			}
			CloseAllPins();
		}

		void CloseAllPins()
		{
			// One save for all of them, not one per pin.
			const bool free = g_pinSettings.free;
			for (int k = PinCount() - 1; k >= 0; --k)
				UnpinSlot(k, false);
			// Closing every pin closes the held ones too.
			g_held.clear();
			if (free)
				CommitPinFreeAnchors();
			CommitPinnedRecipes();
			PublishPinState();
		}

		// Pinned cards show their controls (the unpin X, the "_" collapse button, Open
		// and Planner), and the arrow over the pins shows, while the Codex is open, a
		// game screen has the mouse cursor up (the Escape menu, a machine menu, the
		// recipe station, the inventory, the build menu), or the loader's overlay
		// is open. Both ask this one function.
		bool PinsEditable(IModLoaderImGui* imgui)
		{
			IPluginHooks* hooks = GetHooks();
			return CodexPinLayout::PinsInteractive(
				CodexUIActive(imgui),
				CodexTooltipPin::PinLayerMenuUp(CodexTooltipPin::UIState()),
				hooks && hooks->UI && hooks->UI->IsOverlayOpen());
		}

		// Every pin has been drawn and placed, so its window has a size and a spot.
		bool PinsDrawn()
		{
			for (int k = 0; k < PinCount(); ++k)
				if (!g_pins[k].rect.valid || g_pins[k].placePending)
					return false;
			return true;
		}

		// Works out whether the arrow shows and the pins are tucked this frame; run
		// by the first pin's render and by the arrow's own. The game screens are the
		// loader's UI state bits, as of its last game tick. The arrow's window stays
		// up while the pins are tucked, even with no menu, so this keeps running and
		// brings the arrow back when the controls show again.
		// A rescan (after a save is loaded again) can give every recipe a new native
		// pointer. The pins and the open recipe are found again by the recipe's name.
		void FollowCatalogue()
		{
			const std::shared_ptr<const CodexRecipes::Catalogue> now = CodexRecipes::GetCatalogue();
			if (!now || now == g_followedCatalogue)
				return;

			const CodexRecipes::RecipeInfo* selected = now->Key(g_selectedRecipeKey);
			g_selectedNativeRecipe = selected ? selected->nativeRecipe : nullptr;
			for (PinSlot& slot : g_pins)
			{
				const CodexRecipes::RecipeInfo* found = slot.nativeRecipe ? now->Key(slot.recipeKey) : nullptr;
				if (found)
					slot.nativeRecipe = found->nativeRecipe;
			}
			g_followedCatalogue = now;
			PublishPinState(); // it may have run with no recipe list
		}

		void UpdatePinLayer(IModLoaderImGui* imgui)
		{
			FollowCatalogue();

			// Saved tucked: once the restored pins have settled they go in at once.
			if (g_tuckRestore && g_layerWidget && PinCount() > 0)
			{
				g_tuckSettleChecks = PinsDrawn() ? g_tuckSettleChecks + 1 : 0;
				if (g_tuckSettleChecks >= kTuckSettleChecks)
				{
					g_tuckRestore = false;
					g_pinsTucked.store(true, std::memory_order_relaxed);
					g_tuckT = 1.0f;
					SetPinsHidden(true);
					for (int k = 0; k < PinCount(); ++k)
						g_pins[k].hints.extra_window_flags &= ~kPinUnseenFlags;
				}
			}

			g_layerState = CodexPinLayout::PinLayerNow(
				PinCount(), g_pinsTucked.load(std::memory_order_relaxed), PinsEditable(imgui), g_layerWidget != nullptr);
			// Also while pins brought out with no menu up are still on their way.
			SetPinLayerArrowShown(g_layerState.arrowShown || g_layerState.pinsTucked || g_tuckT > 0.0f);
		}

		// What a pinned window shows below its title bar.
		void RenderPinContent(IModLoaderImGui* imgui, const PinSlot& slot, bool interactive)
		{
			const auto found = CodexRecipes::FindByNativeRecipe(slot.nativeRecipe);
			if (!found)
			{
				imgui->TextDisabled("Recipe unavailable.");
				return;
			}
			const CodexRecipes::RecipeInfo& info = *found;

			const float iconSize = OneLineIconSize(imgui);

			char line[256];
			snprintf(line, sizeof(line), "%s  -  %.1fs", info.buildingName.c_str(), info.buildTimeSeconds);
			imgui->TextDisabled(line);

			for (const CodexRecipes::RecipeItemRef& input : info.inputs)
			{
				// One group, so a right-click on the icon or the text pins the ingredient's recipe.
				// (The pin's own product is already pinned, so it has no hook.)
				imgui->BeginGroup();
				CodexIcons::Draw(imgui, input.itemImage, iconSize);
				const float rate = info.buildTimeSeconds > 0.0f
					? (static_cast<float>(input.count) / info.buildTimeSeconds) * 60.0f
					: 0.0f;
				if (rate > 0.0f)
					snprintf(line, sizeof(line), "%dx %s  (%.1f/min)", input.count, input.displayName.c_str(), rate);
				else
					snprintf(line, sizeof(line), "%dx %s", input.count, input.displayName.c_str());
				imgui->AlignTextToFramePadding();
				imgui->Text(line);
				imgui->EndGroup();
				if (interactive)
					PinOnRightClick(imgui, input.uniqueItemName);
			}

			imgui->Separator();

			CodexIcons::Draw(imgui, info.output.itemImage, iconSize);
			if (info.outputsPerMinute > 0.0f)
				snprintf(line, sizeof(line), "%dx %s  (%.1f/min)", info.output.count, info.output.displayName.c_str(), info.outputsPerMinute);
			else
				snprintf(line, sizeof(line), "%dx %s", info.output.count, info.output.displayName.c_str());
			imgui->AlignTextToFramePadding();
			imgui->Text(line);

			if (interactive)
			{
				if (imgui->SmallButton("Open"))
					OpenDetail(info.nativeRecipe);
				imgui->SameLine(0.0f, 6.0f);
				RenderLaunchPlannerButton(imgui, info);
			}
		}

		void RenderPinSlot(int index, IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			PinSlot& slot = g_pins[index];

			// Restored under a saved tuck: measured and placed without being seen.
			const bool unseen = g_tuckRestore;

			// A placement requested last frame has now been applied - stop
			// forcing it.
			slot.hints.pos_x = -1.0f;
			slot.hints.pos_y = -1.0f;

			float winX = 0.0f, winY = 0.0f, winW = 0.0f, winH = 0.0f;
			imgui->GetWindowPos(&winX, &winY);
			imgui->GetWindowSize(&winW, &winH);
			if (winW > 0.0f && winH > 0.0f)
				slot.rect = { winX, winY, winW, winH, true };
			float cursorX = 0.0f, cursorY = 0.0f;
			imgui->GetCursorScreenPos(&cursorX, &cursorY);
			const float windowPadX = cursorX - winX; // the theme's WindowPadding

			imgui->GetDisplaySize(&g_displayW, &g_displayH);

			// The first pin's render sets up the frame for every pin: the clock, then the
			// grouping and spots, before any pin begins.
			if (index == 0)
			{
				AdvancePinClock(imgui);
				UpdatePinGrouping(imgui);
				UpdatePinLayer(imgui);
			}

			// Grouped: dragging any pin moves the whole group. The lead is moved by
			// the window itself; a press on another pin is handed to the lead, which
			// then follows the mouse, and that pin is placed by the layout like every
			// follower. Ungrouped: every pin is dragged on its own.
			const bool follower = !g_pinSettings.free && index != 0;
			StepCollapse(imgui, slot, winH);
			int windowFlags = slot.sizedFixed ? kPinWindowFlags | kPinHeldFlags : kPinWindowFlags;
			if (follower)
				windowFlags |= PluginWindowFlags_NoMove;
			if (unseen && g_tuckRestore)
				windowFlags |= kPinUnseenFlags;
			slot.hints.extra_window_flags = windowFlags;

			if (g_pinSettings.free)
			{
				// Every pin is moved by hand and never moves another.
				PlaceFreePin(imgui, index, slot);
				SaveDraggedPin(imgui, index, slot);
				ShowDragCursor(imgui);
			}
			else if (!follower)
			{
				slot.applyFree = false;

				// On the Right edge the lead keeps its right edge when its window
				// grows, as it does when the Codex opens and the buttons show.
				const bool edgeAnchored = g_pinSettings.edge == PinEdge::Right &&
					!g_pinSettings.anchors[g_pinSettings.cascade ? 1 : 0].set;
				GrabLeadFromFollower(imgui, slot);
				if (!g_pinSwitchPending && (g_pinReanchor || g_displayW != g_pinAnchoredW || g_displayH != g_pinAnchoredH ||
					(edgeAnchored && slot.rect.w != g_pinAnchoredLeadW)))
					AnchorLead(imgui, slot);
				SaveDraggedPin(imgui, 0, slot);
				PlacePins(imgui, slot);
				ShowDragCursor(imgui);
			}
			else
			{
				// The rest follow the lead, which has already asked for their
				// positions this frame. A press on one starts a drag of the group.
				slot.applyFree = false;
				if (imgui->IsMouseClicked(0, false) && imgui->IsWindowHovered(0) && !imgui->IsAnyItemHovered())
				{
					g_pinGrab.pending = true;
					imgui->GetMousePos(&g_pinGrab.mouseX, &g_pinGrab.mouseY);
				}
				ShowDragCursor(imgui);
			}

			// The layout has set this frame's targets: the glides move towards them.
			if (index == 0)
				StepPinGlides();

			// Everything below is drawn at no alpha, one title bar down: the window has
			// none now, and its height is the same with or without.
			if (unseen)
			{
				imgui->PushStyleVarFloat(kStyleVarAlpha, 0.0f);
				float contentX = 0.0f, contentY = 0.0f;
				imgui->GetCursorScreenPos(&contentX, &contentY);
				imgui->SetCursorScreenPos(contentX, contentY + imgui->GetFrameHeight());
			}

			const bool interactive = !unseen && PinsEditable(imgui);
			const bool ctrl = interactive && CtrlHeld();

			// The content is a group so its right edge is known to the title buttons,
			// which are submitted after it: ImGui sizes a window to fit its items, so
			// buttons placed from the window's right edge would keep it from ever
			// shrinking. Their right end is the content's, which is the window's less
			// its padding (the cursor started that far in) once it has fitted.
			imgui->BeginGroup();
			RenderPinContent(imgui, slot, interactive);
			imgui->EndGroup();

			TitleClicks titleClicks;
			if (interactive)
			{
				float contentRight = 0.0f, contentBottom = 0.0f;
				imgui->GetItemRectMax(&contentRight, &contentBottom);
				titleClicks = RenderTitleButtons(imgui, slot, ctrl, (std::min)(contentRight, winX + winW - windowPadX));
			}
			ActOnTitleClicks(index, titleClicks, ctrl);
			if (unseen)
				imgui->PopStyleVar(1);
		}

		template <int Index>
		void RenderPinSlotThunk(IModLoaderImGui* imgui)
		{
			RenderPinSlot(Index, imgui);
		}

		template <int... Indices>
		constexpr auto MakePinRenderFns(std::integer_sequence<int, Indices...>)
		{
			return std::array<PluginImGuiRenderCallback, sizeof...(Indices)>{ &RenderPinSlotThunk<Indices>... };
		}

		constexpr auto kPinRenderFns = MakePinRenderFns(std::make_integer_sequence<int, kMaxPins>{});

		// The arrow's glyphs, from the loader's Material Icons font.
		constexpr const char* kIconTuck   = "\xEE\xAB\x8F"; // U+EACF keyboard_double_arrow_up: the pins are out, a click tucks them in
		constexpr const char* kIconUntuck = "\xEE\xAB\x90"; // U+EAD0 keyboard_double_arrow_down: the pins are tucked, a click brings them out

		constexpr int kLayerArrowFlags = PluginWindowFlags_NoTitleBar | PluginWindowFlags_NoResize |
			PluginWindowFlags_NoMove | PluginWindowFlags_NoScrollbar | PluginWindowFlags_NoBackground |
			PluginWindowFlags_AlwaysAutoResize | PluginWindowFlags_NoSavedSettings |
			PluginWindowFlags_PauseMenuMouseInputs;

		// How far the arrow's window sits from the pin it is beside, less than the
		// theme's ItemSpacing: the window's own padding (WindowPadding) is between
		// its button and the window's edge, so the window goes this much closer to
		// the pin (read from its last frame) to leave one ItemSpacing between the
		// button and the pin.
		float g_layerGapCloser = 0.0f;

		// Moves the tuck on one frame towards the player's choice. The pins' windows
		// are hidden from the first step in until the last step out. With the arrow
		// not shown (no menu is up) the choice is taken at once, so a tuck that was
		// on its way when the menu closed finishes, and tucked pins stay tucked.
		// A tuck asked for by its key is animated there too.
		void StepTuck(bool tucked)
		{
			const bool target = tucked && PinCount() > 0;
			float t = g_tuckT;
			if (!g_layerState.arrowShown && !g_tuckEase)
				t = target ? 1.0f : 0.0f;
			else
			{
				const float step = g_pinDeltaTime / kCollapseSeconds;
				t = target ? (std::min)(1.0f, t + step) : (std::max)(0.0f, t - step);
			}
			if ((t > 0.0f) != (g_tuckT > 0.0f))
				SetPinsHidden(t > 0.0f);
			g_tuckT = t;
			if (t == (target ? 1.0f : 0.0f))
				g_tuckEase = false;
		}

		// While the pins are on their way in or out, each is a card, as wide and
		// high as the pin was, shrinking into the arrow's button or growing out of
		// it. It is drawn behind the arrow's window, so the button stays on top.
		void DrawTuckingCards(IModLoaderImGui* imgui, const CodexPinLayout::Rect& button)
		{
			const PluginDrawList dl = imgui->GetBackgroundDrawList();
			const unsigned int fill = imgui->GetColorU32FromCol(kColWindowBg, 1.0f);
			const unsigned int border = imgui->GetColorU32FromCol(kColBorder, 1.0f);
			for (int k = 0; k < PinCount(); ++k)
			{
				const PinRect& pin = g_pins[k].rect;
				if (!pin.valid)
					continue;
				const CodexPinLayout::Rect card = CodexPinLayout::TuckRectAt({ pin.x, pin.y, pin.w, pin.h }, button, g_tuckT);
				imgui->DL_AddRectFilled(dl, card.x, card.y, card.x + card.w, card.y + card.h, fill, 0.0f, 0);
				imgui->DL_AddRect(dl, card.x, card.y, card.x + card.w, card.y + card.h, border, 0.0f, 0, 1.0f);
			}
		}

		// Where the arrow goes by the pins as last drawn, for an arrow arrowH high;
		// false when none has been drawn yet.
		bool PinLayerSpotNow(IModLoaderImGui* imgui, float arrowH, CodexPinLayout::ArrowSpot& spot)
		{
			float screenW = 0.0f, screenH = 0.0f;
			imgui->GetDisplaySize(&screenW, &screenH);

			CodexPinLayout::Point at[kMaxPins];
			CodexPinLayout::Size sizes[kMaxPins];
			int count = 0;
			for (int k = 0; k < PinCount(); ++k)
			{
				const PinRect& rect = g_pins[k].rect;
				if (!rect.valid)
					continue;
				at[count] = { rect.x, rect.y };
				sizes[count] = { rect.w, rect.h };
				++count;
			}
			if (count == 0)
				return false;
			spot = CodexPinLayout::PinLayerArrowSpot(at, sizes, count, arrowH, screenW, screenH);
			return true;
		}

		// The arrow's window, put on the right edge of the top pin for the next frame.
		void RenderPinLayerArrow(IModLoaderImGui* imgui)
		{
			if (!CodexFields::RecipeCodex.On())
				return;

			// With the pins tucked away their windows do not run the frame's setup.
			if (g_tuckT > 0.0f)
				AdvancePinClock(imgui);
			UpdatePinLayer(imgui);

			// Tucked with no menu up there is no button: the window is empty and takes
			// no mouse, and is only here to keep this running for the next menu.
			if (!g_layerState.arrowShown)
			{
				g_layerHints.extra_window_flags = kLayerArrowFlags | PluginWindowFlags_NoMouseInputs;
				const bool wasTucking = g_tuckT > 0.0f;
				StepTuck(g_pinsTucked.load(std::memory_order_relaxed));
				// Animated by its key: the cards go to where the arrow would be.
				const float side = imgui->GetFrameHeight();
				CodexPinLayout::ArrowSpot spot{};
				if ((wasTucking || g_tuckT > 0.0f) && g_tuckT < 1.0f && PinLayerSpotNow(imgui, side, spot))
					DrawTuckingCards(imgui, { spot.at.x - side, spot.at.y - spot.pivotY * side, side, side });
				return;
			}
			g_layerHints.extra_window_flags = kLayerArrowFlags;

			float winX = 0.0f, winY = 0.0f, winW = 0.0f, winH = 0.0f;
			imgui->GetWindowPos(&winX, &winY);
			imgui->GetWindowSize(&winW, &winH);
			float curX = 0.0f, curY = 0.0f;
			imgui->GetCursorScreenPos(&curX, &curY);
			const float windowPadY = curY - winY; // the theme's WindowPadding

			CodexPinLayout::ArrowSpot spot{};
			const bool drawn = PinLayerSpotNow(imgui, winH, spot);
			if (drawn)
			{
				g_layerHints.pos_x = spot.at.x;
				// Above the pin the window moves down, under it up.
				g_layerHints.pos_y = spot.at.y + (spot.pivotY == 1.0f ? g_layerGapCloser : -g_layerGapCloser);
				g_layerHints.pivot_y = spot.pivotY;
			}

			// A button of its own size with the icon drawn over it, centred. Until the
			// window has been measured and given its spot, an empty item of the same
			// size stands in for it.
			const float frameH = imgui->GetFrameHeight();
			const bool placing = g_layerPlaceFrames < kLayerPlaceFrames;
			if (placing && drawn)
				++g_layerPlaceFrames;
			bool clicked = false;
			if (placing)
				imgui->Dummy(frameH, frameH);
			else
				clicked = imgui->ButtonSized("###CodexPinLayerArrow", frameH, frameH);
			float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
			imgui->GetItemRectMin(&minX, &minY);
			imgui->GetItemRectMax(&maxX, &maxY);
			const bool hovered = imgui->IsItemHovered();
			if (clicked)
			{
				CommitPinsTucked(!g_pinsTucked.load(std::memory_order_relaxed));
				g_tuckEase = false;
			}
			const bool tucked = g_pinsTucked.load(std::memory_order_relaxed);
			if (!placing)
				DrawIconCentred(imgui, imgui->GetWindowDrawList(), tucked ? kIconUntuck : kIconTuck,
					(minX + maxX) * 0.5f, (minY + maxY) * 0.5f);
			// The cursor is now one ItemSpacing below the button.
			float afterX = 0.0f, afterY = 0.0f;
			imgui->GetCursorScreenPos(&afterX, &afterY);
			g_layerGapCloser = windowPadY - (afterY - maxY);
			if (hovered && !placing)
			{
				const char* action = tucked ? "Bring the pins back out." : "Tuck the pins into this button.";
				char tip[128];
				if (g_tuckKeyShown.empty())
					snprintf(tip, sizeof(tip), "%s", action);
				else
				{
					// The key is printed with a backtick; the loader calls it Tilde.
					std::string label = g_tuckKeyShown;
					const size_t tilde = label.find("Tilde");
					if (tilde != std::string::npos)
						label.replace(tilde, 5, "`");
					snprintf(tip, sizeof(tip), "%s (%s)", action, label.c_str());
				}
				imgui->SetTooltip(tip);
			}

			// The frame the pins show again is drawn too, so they take over from the
			// cards without a gap.
			const bool wasTucking = g_tuckT > 0.0f;
			StepTuck(tucked);
			if ((wasTucking || g_tuckT > 0.0f) && g_tuckT < 1.0f)
				DrawTuckingCards(imgui, { minX, minY, maxX - minX, maxY - minY });
		}

		void RegisterPinLayerArrow(IPluginSelf* self)
		{
			g_layerHints.width   = 0.0f;
			g_layerHints.height  = 0.0f;
			g_layerHints.pos_x   = -1.0f; // placed by RenderPinLayerArrow
			g_layerHints.pos_y   = -1.0f;
			g_layerHints.pivot_x = 1.0f;
			g_layerHints.pivot_y = 1.0f;
			g_layerHints.size_cond = 0;
			g_layerHints.pos_cond  = 0; // Always
			g_layerHints.extra_window_flags = kLayerArrowFlags;

			g_layerDesc.name        = "##CodexPinLayer";
			g_layerDesc.renderFn    = &RenderPinLayerArrow;
			g_layerDesc.windowHints = &g_layerHints;
			g_layerWidget = self->hooks->UI->RegisterWidget(&g_layerDesc);
			if (g_layerWidget)
				self->hooks->UI->SetWidgetVisible(g_layerWidget, false);
			g_layerShown = false;
		}

		void UnregisterPinLayerArrow(IPluginSelf* self)
		{
			if (g_layerWidget)
			{
				self->hooks->UI->UnregisterWidget(g_layerWidget);
				g_layerWidget = nullptr;
			}
			g_tuckT = 0.0f;
			g_tuckEase = false;
			g_layerPlaceFrames = 0;
			g_layerShown = false;
		}

		void RegisterPinSlots(IPluginSelf* self)
		{
			for (int i = 0; i < kMaxPins; ++i)
			{
				PinSlot& slot = g_pins[i];
				snprintf(slot.title, sizeof(slot.title), "Pinned Recipe###CodexPin%d", i);

				slot.hints.width  = 0.0f;
				slot.hints.height = 0.0f;
				slot.hints.pos_x  = -1.0f;
				slot.hints.pos_y  = -1.0f;
				slot.hints.size_cond = 0;
				slot.hints.pos_cond  = 0;
				slot.hints.extra_window_flags = kPinWindowFlags;

				slot.desc.name        = slot.title;
				slot.desc.renderFn    = kPinRenderFns[i];
				slot.desc.windowHints = &slot.hints;

				slot.widget = self->hooks->UI->RegisterWidget(&slot.desc);
				if (slot.widget)
					self->hooks->UI->SetWidgetVisible(slot.widget, false);
			}
		}

		void UnregisterPinSlots(IPluginSelf* self)
		{
			for (PinSlot& slot : g_pins)
			{
				if (slot.widget)
					self->hooks->UI->UnregisterWidget(slot.widget);
			}
		}

		// Back to new slots, so nothing of an earlier pin shows when the codex
		// comes back on. Only after every widget that reads g_pins is gone.
		void ResetPinSlots()
		{
			for (PinSlot& slot : g_pins)
				slot = PinSlot{};
		}

		void ResetSelectionState()
		{
			g_selectedNativeRecipe = nullptr;
			g_selectedRecipeKey.clear();
			g_selectedBuildingGroup.clear();
			g_requestedTab = DetailTab::None;
			g_requestedTier = 0;
			g_restoreCatalogue.reset();
			g_restoreRender = false;
			g_closeRender = false;
			ResetGoToItem();
			{
				std::lock_guard<std::mutex> lock(g_gamePinMutex);
				g_gamePinItem.clear();
				g_gamePinName.clear();
			}
			{
				std::lock_guard<std::mutex> lock(g_noteMutex);
				g_noteAsked.clear();
			}
			g_noteText.clear();
		}
	}

	void Init(IPluginSelf* self)
	{
		g_self = self;

		if (!self->hooks->UI)
		{
			LOG_WARN("CodexUI: UI hooks unavailable (server/generic build) - Codex search disabled.");
			return;
		}

		g_searchHints.width  = 440.0f;
		g_searchHints.height = 0.0f;
		g_searchHints.pos_x  = -1.0f; // placed by PlaceSearchBox each time it opens
		g_searchHints.pos_y  = -1.0f;
		g_searchHints.pivot_x = 0.5f;
		g_searchHints.pivot_y = 0.0f; // Top-anchored so growth expands downward, not from center
		g_searchHints.size_cond = 0; // Always
		g_searchHints.pos_cond  = 0; // Always - for the frames it is placed on
		g_searchHints.extra_window_flags = kSearchWindowFlags | PluginWindowFlags_NoScrollbar;

		g_searchDesc.name        = "Codex Search";
		g_searchDesc.renderFn    = &RenderSearchWidget;
		g_searchDesc.windowHints = &g_searchHints;
		g_searchWidget = self->hooks->UI->RegisterWidget(&g_searchDesc);
		if (g_searchWidget)
			self->hooks->UI->SetWidgetVisible(g_searchWidget, false);

		// Registered as a Panel (not a Widget) so it gets the same
		// freely-resizable/movable window as every other plugin's info
		// window (BetterCheats, ProductionViewer) - Widgets are meant for
		// pinned, non-resizable overlays like the search box above.
		g_detailDesc.buttonLabel = "Codex";
		g_detailDesc.windowTitle = "Codex";
		g_detailDesc.renderFn    = &RenderDetailWidget;
		g_detailDesc.titleBarFn  = &RenderDetailTitleBar;
		g_detailPanel = self->hooks->UI->RegisterPanel(&g_detailDesc);
		self->hooks->UI->RegisterOnPanelWindowClosed(&OnDetailPanelClosed);

		// Zero-size, input-less and backgroundless: it exists for one frame
		// only, to run the work handed to it (RenderCloserWidget) outside the
		// panel render loop.
		g_closerHints.width   = 1.0f;
		g_closerHints.height  = 1.0f;
		g_closerHints.pos_x   = 0.0f;
		g_closerHints.pos_y   = 0.0f;
		g_closerHints.pivot_x = 0.0f;
		g_closerHints.pivot_y = 0.0f;
		g_closerHints.size_cond = 0;
		g_closerHints.pos_cond  = 0;
		g_closerHints.extra_window_flags = PluginWindowFlags_NoTitleBar | PluginWindowFlags_NoResize |
			PluginWindowFlags_NoMove | PluginWindowFlags_NoScrollbar | PluginWindowFlags_NoBackground |
			PluginWindowFlags_NoSavedSettings | PluginWindowFlags_NoMouseInputs;

		g_closerDesc.name        = "##CodexCloser";
		g_closerDesc.renderFn    = &RenderCloserWidget;
		g_closerDesc.windowHints = &g_closerHints;
		g_closerWidget = self->hooks->UI->RegisterWidget(&g_closerDesc);
		if (g_closerWidget)
			self->hooks->UI->SetWidgetVisible(g_closerWidget, false);

		// The closer's window again: it draws on the foreground list, not in it.
		g_noteDesc.name        = "##CodexPinNote";
		g_noteDesc.renderFn    = &RenderPinNote;
		g_noteDesc.windowHints = &g_closerHints;
		g_noteWidget = self->hooks->UI->RegisterWidget(&g_noteDesc);
		if (g_noteWidget)
			self->hooks->UI->SetWidgetVisible(g_noteWidget, false);

		CodexConfig::Config::GetSearchBoxPos(g_searchSavedX, g_searchSavedY);
		g_searchSavedWidth = CodexConfig::Config::GetSearchBoxWidth();
		g_escapeCloses.store(CodexConfig::Config::GetEscapeCloses(), std::memory_order_relaxed);
		LoadPinSettings();
		RegisterPinSlots(self);
		RegisterPinLayerArrow(self);
		LoadSavedPins();
		g_tuckKeyShown = CodexConfig::Config::GetTuckKey();
		self->hooks->UI->RegisterOnConfigChanged(self, &OnConfigChanged);

		g_searchKeyBinding.Bind(CodexConfig::Config::GetSearchKey());
		g_codexKeyBinding.Bind(CodexConfig::Config::GetCodexKey());
		g_tuckKeyBinding.Bind(g_tuckKeyShown.c_str());

		LOG_INFO("CodexUI: search, detail and pin windows registered");
	}

	void Tick()
	{
		TickGoButton();
		TickSearchTrack();

		const std::shared_ptr<const CodexRecipes::Catalogue> catalogue = CodexRecipes::GetCatalogue();
		if (!catalogue || catalogue == g_restoreCatalogue)
			return;

		// A new recipe list, so saved pins may be able to be made. That takes the
		// render thread, which the closer widget gives.
		g_restoreCatalogue = catalogue;
		g_restoreRender = true;
		if (g_self && g_self->hooks->UI && g_closerWidget)
			g_self->hooks->UI->SetWidgetVisible(g_closerWidget, true);
	}

	void PinProductOf(const std::string& uniqueItemName, const std::string& name)
	{
		if (!g_self || !g_self->hooks->UI || uniqueItemName.empty())
			return;
		if (!g_closerWidget)
		{
			RefusePin(CodexPinRefusal::Reason::Failed, name);
			return;
		}

		{
			std::lock_guard<std::mutex> lock(g_gamePinMutex);
			g_gamePinItem = uniqueItemName;
			g_gamePinName = name;
		}
		g_self->hooks->UI->SetWidgetVisible(g_closerWidget, true);
	}

	CodexPinRefusal::Reason PinClickRefusal(const std::string& uniqueItemName)
	{
		if (!g_closerWidget)
			return CodexPinRefusal::Reason::Failed;

		PinState state;
		{
			std::lock_guard<std::mutex> lock(g_pinStateMutex);
			state = g_pinState;
		}
		const bool pinned = std::find(state.products.begin(), state.products.end(), uniqueItemName) != state.products.end();
		void* recipe = nullptr;
		return RefusalOf(PinRule(pinned, state.freeSlot, uniqueItemName, recipe));
	}

	void RefusePin(CodexPinRefusal::Reason reason, const std::string& name)
	{
		LogPinRefused(reason, name);
		if (CodexPinRefusal::OnScreen(reason))
			ShowPinNote(CodexPinRefusal::NoteText(reason, name));
	}

	void StopConfigUpdates(IPluginSelf* self)
	{
		if (self->hooks->UI)
			self->hooks->UI->UnregisterOnConfigChanged(self, &OnConfigChanged);
	}

	void Shutdown(IPluginSelf* self)
	{
		if (!self->hooks->UI)
		{
			ResetSelectionState();
			g_self = nullptr;
			return;
		}

		CloseSearch();
		CloseDetailNow();

		if (g_closerWidget)
		{
			self->hooks->UI->UnregisterWidget(g_closerWidget);
			g_closerWidget = nullptr;
		}
		if (g_noteWidget)
		{
			self->hooks->UI->UnregisterWidget(g_noteWidget);
			g_noteWidget = nullptr;
		}

		g_searchKeyBinding.Unbind();
		g_codexKeyBinding.Unbind();
		g_tuckKeyBinding.Unbind();
		g_tuckKeyPresses.store(0);

		if (g_searchWidget)
		{
			self->hooks->UI->UnregisterWidget(g_searchWidget);
			g_searchWidget = nullptr;
		}

		UnregisterPinSlots(self);
		UnregisterPinLayerArrow(self);

		self->hooks->UI->UnregisterOnPanelWindowClosed(&OnDetailPanelClosed);
		if (g_detailPanel)
		{
			self->hooks->UI->UnregisterPanel(g_detailPanel);
			g_detailPanel = nullptr;
		}

		// Every widget and the panel are unregistered; nothing reads this state now.
		ResetPinSlots();
		PublishPinState();
		ResetSelectionState();
		g_self = nullptr;
	}
}
