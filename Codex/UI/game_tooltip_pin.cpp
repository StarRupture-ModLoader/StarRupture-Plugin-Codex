#include "game_tooltip_pin.h"
#include "codex_ui.h"
#include "Icons/codex_icons.h"
#include "Recipes/codex_recipes.h"
#include "Planner/codex_planner.h"
#include "Plugin Core/Helpers/plugin_helpers.h"
#include "Plugin Core/Config/plugin_config.h"
#include "Plugin Core/codex_fields.h"
#include "UI/key_binding.h"

#include "ChimeraUI_classes.hpp"
#include "CommonUI_structs.hpp"
#include "WBP_ActionButton_classes.hpp"
#include "WBP_ActionButton_parameters.hpp"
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
		// the Codex's pin and its hint stay off those tooltips; a recipe list or a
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

		// ---- The hint: "Pin to Codex" and "Open in Planner" rows in the tooltip's body ----
		//
		// The tooltip (WBP_ToolTipWidget_C) lays its text out in a vertical list
		// that holds the header, the description and "Crafted in", and ends with
		// a spacer that keeps the text off the frame's bottom edge. Each row is
		// the game's own WBP_ActionButton_C, set up as the tooltip's own "Expand"
		// row is: that row's slot, and the key icon shown through the button's
		// input action. Icon box sizes, label font and the spacing inside the
		// button are copied from that row as it is at run time. The rows go in
		// above the closing spacer. The game's action prompt, which hangs below
		// the tooltip, is left as it is. One set
		// of rows per tooltip, taken out again on unload. Off unless the hidden
		// setting Menu.GameTooltipHints is true.

		constexpr float kWatchSeconds = 0.25f; // between looks for a new tooltip

		struct HintRow
		{
			ObjectRef<SDK::UUserWidget> tooltip; // compared, never called
			ObjectRef<SDK::UUserWidget> row;        // "Pin to Codex"
			ObjectRef<SDK::UUserWidget> plannerRow; // "Open in Planner"
		};

		std::vector<HintRow> g_rows;
		float g_sinceLook = 0.0f;
		bool g_hintsOn = false;                // Menu.GameTooltipHints, read once at Init
		std::atomic<uint64_t> g_uiState{ 0 }; // the loader's UI state, for the render thread

		// Game thread, from the loader's tick, when a bit Codex follows changes.
		void OnUIStateChanged(uint64_t /*oldState*/, uint64_t newState, void* /*userData*/)
		{
			g_uiState.store(newState, std::memory_order_relaxed);
		}

		void HintProblem(const std::string& what)
		{
			LOG_DEBUG("CodexTooltipHint: no row added: %s.", what.c_str());
		}

		// A key binding as a row names it: the last key, whose icon the row
		// shows, the keys held with it, and the whole binding spelled out
		// ("Ctrl+Right-click") for when there is no icon.
		struct KeyLabel
		{
			std::string key;       // the game's name for the binding's last key
			std::string modifiers; // the keys held with it, for a person ("Ctrl")
			std::string spelled;   // the whole binding for a person
		};

		std::string FriendlyKey(const std::string& token)
		{
			if (EqualsNoCase(token, "RightMouseButton")) return "Right-click";
			if (EqualsNoCase(token, "LeftMouseButton")) return "Left-click";
			if (EqualsNoCase(token, "MiddleMouseButton")) return "Middle-click";
			return token;
		}

		KeyLabel LabelOf(const std::string& binding)
		{
			std::vector<std::string> tokens;
			size_t from = 0;
			while (from <= binding.size())
			{
				size_t plus = binding.find('+', from);
				if (plus == std::string::npos)
					plus = binding.size();
				if (plus > from)
					tokens.push_back(binding.substr(from, plus - from));
				from = plus + 1;
			}

			KeyLabel label;
			for (size_t i = 0; i < tokens.size(); ++i)
			{
				label.spelled += (i ? "+" : "") + FriendlyKey(tokens[i]);
				if (i + 1 < tokens.size())
					label.modifiers += (i ? "+" : "") + FriendlyKey(tokens[i]);
			}
			if (!tokens.empty())
				label.key = tokens.back();
			return label;
		}

		// The input action the key icon is drawn from: the row of the tooltip's
		// own action table (the one its "Expand" row names) whose keyboard key is
		// `key`. The table is null when there is none, and `why` says why.
		SDK::FDataTableRowHandle KeyAction(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip, const std::string& key, std::string& why)
		{
			SDK::FDataTableRowHandle found{};
			const SDK::FDataTableRowHandle* expand = CodexFields::TooltipExpandHandle.In(properties, tooltip);
			SDK::UDataTable* table = expand ? expand->DataTable : nullptr;
			if (!table)
			{
				why = "the tooltip names no input action table";
				return found;
			}
			if (!table->RowStruct || !EqualsNoCase(table->RowStruct->GetName(), "CommonInputActionDataBase"))
			{
				why = "the tooltip's action table is not one of input actions";
				return found;
			}
			for (int i = 0; i < table->RowMap.NumAllocated(); ++i)
			{
				if (!table->RowMap.IsValidIndex(i))
					continue;
				const auto& row = table->RowMap[i];
				const auto* action = reinterpret_cast<const SDK::FCommonInputActionDataBase*>(row.Value());
				if (action && EqualsNoCase(action->KeyboardInputTypeInfo.Key.KeyName.ToString(), key))
				{
					found.DataTable = table;
					found.RowName = row.Key();
					return found;
				}
			}
			why = "the game's input actions have none on '" + key + "'";
			return found;
		}

		// The vertical list the tooltip's text is laid out in: the parent of its
		// header line, else of its "Crafted in" box. Null when neither is one.
		SDK::UPanelWidget* TooltipBody(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip, std::string& seen)
		{
			SDK::UWidget* anchors[2] = {};
			SDK::UUserWidget** header = CodexFields::TooltipInfoWidget.In(properties, tooltip);
			anchors[0] = header ? *header : nullptr;
			SDK::USizeBox** crafted = CodexFields::TooltipCraftedIn.In(properties, tooltip);
			anchors[1] = crafted ? *crafted : nullptr;

			for (SDK::UWidget* anchor : anchors)
			{
				SDK::UPanelWidget* parent = anchor ? anchor->GetParent() : nullptr;
				if (!parent)
					continue;
				if (parent->IsA(SDK::UVerticalBox::StaticClass()))
					return parent;
				seen += (seen.empty() ? "" : ", ") + (parent->Class ? parent->Class->GetName() : std::string("?"));
			}
			return nullptr;
		}

		// A vertical-list slot's layout, kept by value.
		struct SlotLayout
		{
			bool valid = false;
			SDK::FMargin padding{};
			SDK::FSlateChildSize size{};
			SDK::EHorizontalAlignment horizontal{};
			SDK::EVerticalAlignment vertical{};
		};

		SlotLayout LayoutOf(const SDK::UPanelSlot* slot)
		{
			SlotLayout layout;
			if (!slot || !slot->IsA(SDK::UVerticalBoxSlot::StaticClass()))
				return layout;
			const SDK::UVerticalBoxSlot* theirs = static_cast<const SDK::UVerticalBoxSlot*>(slot);
			layout = { true, theirs->Padding, theirs->Size, theirs->HorizontalAlignment, theirs->VerticalAlignment };
			return layout;
		}

		void Apply(SDK::UPanelSlot* slot, const SlotLayout& layout)
		{
			if (!layout.valid || !slot || !slot->IsA(SDK::UVerticalBoxSlot::StaticClass()))
				return;
			SDK::UVerticalBoxSlot* mine = static_cast<SDK::UVerticalBoxSlot*>(slot);
			mine->SetPadding(layout.padding);
			mine->SetSize(layout.size);
			mine->SetHorizontalAlignment(layout.horizontal);
			mine->SetVerticalAlignment(layout.vertical);
		}

		// The alignment and padding a widget has inside its button, where its
		// slot is of this class on both buttons.
		template <class SlotType>
		bool CopySlot(const SDK::UPanelSlot* from, SDK::UPanelSlot* to)
		{
			if (!from || !to || !from->IsA(SlotType::StaticClass()) || !to->IsA(SlotType::StaticClass()))
				return false;
			const SlotType* theirs = static_cast<const SlotType*>(from);
			SlotType* mine = static_cast<SlotType*>(to);
			mine->SetPadding(theirs->Padding);
			mine->SetHorizontalAlignment(theirs->HorizontalAlignment);
			mine->SetVerticalAlignment(theirs->VerticalAlignment);
			return true;
		}

		void CopyInnerSlot(const SDK::UWidget* from, SDK::UWidget* to)
		{
			if (CopySlot<SDK::UHorizontalBoxSlot>(from->Slot, to->Slot))
				static_cast<SDK::UHorizontalBoxSlot*>(to->Slot)->SetSize(static_cast<const SDK::UHorizontalBoxSlot*>(from->Slot)->Size);
			else if (!CopySlot<SDK::UOverlaySlot>(from->Slot, to->Slot))
				CopySlot<SDK::USizeBoxSlot>(from->Slot, to->Slot);
		}

		void CopySizeOverrides(const SDK::USizeBox* from, SDK::USizeBox* to)
		{
			if (from->bOverride_WidthOverride) to->SetWidthOverride(from->WidthOverride); else to->ClearWidthOverride();
			if (from->bOverride_HeightOverride) to->SetHeightOverride(from->HeightOverride); else to->ClearHeightOverride();
			if (from->bOverride_MinDesiredWidth) to->SetMinDesiredWidth(from->MinDesiredWidth); else to->ClearMinDesiredWidth();
			if (from->bOverride_MinDesiredHeight) to->SetMinDesiredHeight(from->MinDesiredHeight); else to->ClearMinDesiredHeight();
			if (from->bOverride_MaxDesiredWidth) to->SetMaxDesiredWidth(from->MaxDesiredWidth); else to->ClearMaxDesiredWidth();
			if (from->bOverride_MaxDesiredHeight) to->SetMaxDesiredHeight(from->MaxDesiredHeight); else to->ClearMaxDesiredHeight();
		}

		// A widget a button holds in one of its members, or null (logged the
		// first time) when it cannot be read or is not of the expected class.
		template <class Widget>
		Widget* ButtonPart(PluginLazyField<Widget*>& field, IPluginObjectProperties* properties, SDK::UUserWidget* button)
		{
			Widget** part = field.In(properties, button);
			if (part && *part && (*part)->IsA(Widget::StaticClass()))
				return *part;
			static bool logged = false;
			if (!logged)
			{
				logged = true;
				LOG_DEBUG("CodexTooltipHint: part of the action button layout was not found; it keeps its default.");
			}
			return nullptr;
		}

		// Gives a new button the sizes, label font and inner spacing of the
		// game's own row. A new button has only its class's defaults; what the
		// game's row has beyond them is read from it here. A part either button
		// lacks is left as it is.
		void CopyButtonLayout(IPluginObjectProperties* properties, SDK::UUserWidget* model, SDK::UUserWidget* row)
		{
			for (auto* field : { &CodexFields::ButtonSizeBox, &CodexFields::ButtonKeyBox, &CodexFields::ButtonIconBox })
			{
				SDK::USizeBox* theirs = ButtonPart(*field, properties, model);
				SDK::USizeBox* mine = ButtonPart(*field, properties, row);
				if (!theirs || !mine)
					continue;
				CopySizeOverrides(theirs, mine);
				CopyInnerSlot(theirs, mine);
			}

			SDK::UTextBlock* theirs = ButtonPart(CodexFields::ButtonActionName, properties, model);
			SDK::UTextBlock* mine = ButtonPart(CodexFields::ButtonActionName, properties, row);
			if (!theirs || !mine)
				return;
			if (const SDK::FSlateFontInfo* font = CodexFields::TextFont.In(properties, theirs))
				mine->SetFont(*font);
			else
			{
				static bool logged = false;
				if (!logged)
				{
					logged = true;
					LOG_DEBUG("CodexTooltipHint: the label font could not be read; it keeps its default.");
				}
			}
			CopyInnerSlot(theirs, mine);
		}

		// A Blueprint event whose SDK wrapper finds it through an engine address
		// compiled into the SDK, which moves between game builds. It is looked up
		// by name instead, from the button's own class up, so a Blueprint
		// override comes first.
		void SetActionNamePadding(SDK::UWBP_ActionButton_C* button)
		{
			static SDK::FName name;
			SDK::UFunction* function = button->Class->GetFunction(SDK::GetStaticName(L"SetActionNamePadding", name));
			if (!function)
				return;
			SDK::Params::WBP_ActionButton_C_SetActionNamePadding parms{};
			parms.bSet = true;
			button->ProcessEvent(function, &parms);
		}

		// Adds one action row to the tooltip's text list, laid out and keyed as
		// the tooltip's own "Expand" row; empty on success, else why it could not.
		std::string AddOneRow(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip, SDK::UPanelWidget* body,
			SDK::UWidget* model, const std::string& binding, const char* action, ObjectRef<SDK::UUserWidget>& out)
		{
			SDK::UClass* buttonClass = SDK::UWBP_ActionButton_C::StaticClass();
			if (!buttonClass)
				return "the game's action button class is not loaded";

			SDK::UUserWidget* row = SDK::UWidgetBlueprintLibrary::Create(tooltip, buttonClass, tooltip->GetOwningPlayer());
			if (!row)
				return "the game would not create an action button";

			SDK::UTextBlock** nameSlot = CodexFields::ButtonActionName.In(properties, row);
			SDK::UTextBlock* name = nameSlot ? *nameSlot : nullptr;
			if (!name)
				return "the action button has no label";

			// Attached first: the game's own construct code runs on attach and
			// would otherwise overwrite what is set below.
			row->SetVisibility(SDK::ESlateVisibility::HitTestInvisible);
			Apply(body->AddChild(row), LayoutOf(model ? model->Slot : nullptr));
			out.Set(row);

			// The key's icon through the button's input action, as the "Expand"
			// row has it; the keys held with it are named in the label. Without
			// an action for the key, the label names the whole binding.
			const KeyLabel key = LabelOf(binding);
			std::string why;
			const SDK::FDataTableRowHandle keyAction = KeyAction(properties, tooltip, key.key, why);
			SDK::UWBP_ActionButton_C* button = static_cast<SDK::UWBP_ActionButton_C*>(row);
			std::string label = action;
			if (keyAction.DataTable)
			{
				button->SetAction(keyAction, true); // as the Expand row; the label is set below
				button->SetInputActionWidgetVisibility(true);
				SetActionNamePadding(button);
				if (!key.modifiers.empty())
					label += " (hold " + key.modifiers + ")";
			}
			else if (!key.spelled.empty())
			{
				label = key.spelled + ": " + label;
			}
			const std::wstring wide(label.begin(), label.end());
			name->SetText(SDK::UKismetTextLibrary::Conv_StringToText(SDK::FString(wide.c_str())));
			// Last, over what the calls above set.
			if (model && model->IsA(SDK::UWBP_ActionButton_C::StaticClass()))
				CopyButtonLayout(properties, static_cast<SDK::UUserWidget*>(model), row);

			const std::string shape = keyAction.DataTable ? "icon of input action '" + keyAction.RowName.ToString() + "'" : why;
			LOG_DEBUG("CodexTooltipHint: row '%s' added (key '%s', %s).", label.c_str(), key.spelled.c_str(), shape.c_str());
			return {};
		}

		// Adds the pin row, and the planner row when that key is set, to one
		// tooltip, above the spacer that closes its text; empty on success, else
		// why the pin row could not be.
		std::string AddRows(IPluginObjectProperties* properties, SDK::UUserWidget* tooltip, HintRow& entry)
		{
			std::string parents;
			SDK::UPanelWidget* body = TooltipBody(properties, tooltip, parents);
			if (!body)
				return "the tooltip's text is not in a vertical list (found: " + (parents.empty() ? std::string("nothing") : parents) + ")";

			// The tooltip's own "Expand" row, whose layout the new rows take.
			SDK::UUserWidget** prompt = CodexFields::TooltipPrompt.In(properties, tooltip);
			SDK::UUserWidget** expand = (prompt && *prompt) ? CodexFields::PromptExpandAction.In(properties, *prompt) : nullptr;
			SDK::UWidget* model = expand ? *expand : nullptr;

			const int count = body->GetChildrenCount();
			SDK::UWidget* closing = count > 0 ? body->GetChildAt(count - 1) : nullptr;
			if (closing && !closing->IsA(SDK::USpacer::StaticClass()))
				closing = nullptr;

			const std::string pin = AddOneRow(properties, tooltip, body, model, CodexConfig::Config::GetGamePinKey(), "Pin to Codex", entry.row);
			if (!pin.empty())
				return pin;

			const std::string plannerKey = CodexConfig::Config::GetGamePlannerKey();
			if (!plannerKey.empty())
			{
				const std::string why = AddOneRow(properties, tooltip, body, model, plannerKey, "Open in Planner", entry.plannerRow);
				if (!why.empty())
					HintProblem("planner row: " + why);
			}

			// The closing spacer goes back to the end, below the rows, in the
			// slot it had.
			if (closing)
			{
				const SlotLayout kept = LayoutOf(closing->Slot);
				if (body->RemoveChild(closing))
					Apply(body->AddChild(closing), kept);
			}
			return {};
		}

		void WatchTooltips(bool cursorUp)
		{
			IPluginHooks* hooks = GetHooks();
			IPluginObjectProperties* properties = hooks ? hooks->ObjectProperties : nullptr;
			if (!properties || !CodexRecipes::IsReady())
				return;

			if (!cursorUp && g_rows.empty())
				return;

			const Observation seen = Observe();

			// A row whose tooltip the engine no longer lists is forgotten as it is:
			// the tooltip may already be marked unreachable, and is never called.
			g_rows.erase(std::remove_if(g_rows.begin(), g_rows.end(),
				[&](const HintRow& r) { return !Lists(seen.all, r.tooltip); }), g_rows.end());

			if (!cursorUp)
				return;

			std::string slot;
			bool slotRead = false;
			for (SDK::UUserWidget* tooltip : seen.shown)
			{
				const ObjectRef<SDK::UUserWidget> ref(tooltip);
				if (std::any_of(g_rows.begin(), g_rows.end(), [&](const HintRow& r) { return r.tooltip == ref; }))
					continue;

				HintRow entry;
				entry.tooltip = ref;
				if (!slotRead)
				{
					slot = OpenInventorySlot(properties);
					slotRead = true;
				}

				CodexPinRefusal::Reason unused = CodexPinRefusal::Reason::None;
				if (slot.empty() && !MatchProduct(TooltipTitle(properties, tooltip), TooltipImage(properties, tooltip), unused).empty())
				{
					const std::string why = AddRows(properties, tooltip, entry);
					if (!why.empty())
						HintProblem(why);
				}
				g_rows.push_back(entry); // kept even without a row, so this tooltip is not looked at again
			}
		}

		// Takes the rows out of the tooltips that are still alive. Game thread only.
		void RemoveRows()
		{
			const Observation seen = Observe();
			for (HintRow& entry : g_rows)
			{
				if (!Lists(seen.all, entry.tooltip))
					continue;
				if (SDK::UUserWidget* row = entry.row.Get())
					row->RemoveFromParent();
				if (SDK::UUserWidget* row = entry.plannerRow.Get())
					row->RemoveFromParent();
			}
			g_rows.clear();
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

		KeyBinding g_pinKeyBinding{ &OnPinKeyPressed };
		KeyBinding g_plannerKeyBinding{ &OnPlannerKeyPressed };
		// Between Init and Shutdown, the only time a changed key is bound.
		bool g_keysLive = false;
	}

	uint64_t UIState()
	{
		return g_uiState.load(std::memory_order_relaxed);
	}

	void Init(IPluginSelf* self)
	{
		if (!self->hooks->Input || !self->hooks->UI)
			return;

		if (self->hooks->GameMenu)
			self->hooks->GameMenu->RegisterOnUIStateChanged(kUIStateMask, &OnUIStateChanged, nullptr);

		g_hintsOn = CodexConfig::Config::GetGameTooltipHints();

		g_keysLive = true;
		g_pinKeyBinding.Bind(CodexConfig::Config::GetGamePinKey());
		g_plannerKeyBinding.Bind(CodexConfig::Config::GetGamePlannerKey());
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

		// A tooltip can only be open while the player's cursor is up.
		const bool cursorUp = (UIState() & PLUGIN_UI_CURSOR_UP) != 0;

		const std::string askedItem = TakePlannerAsk();
		if (!askedItem.empty())
		{
			// The recipe's own display name, as the Planner button passes it.
			if (const auto catalogue = CodexRecipes::GetCatalogue())
			{
				for (const CodexRecipes::RecipeInfo& recipe : catalogue->recipes)
				{
					if (recipe.output.uniqueItemName == askedItem)
					{
						CodexPlanner::Launch(askedItem, recipe.output.displayName);
						break;
					}
				}
			}
		}

		if (!g_hintsOn)
			return;

		g_sinceLook += deltaSeconds;
		if (g_sinceLook < kWatchSeconds)
			return;
		g_sinceLook = 0.0f;

		try
		{
			WatchTooltips(cursorUp);
		}
		catch (...)
		{
			LOG_WARN("CodexTooltipHint: watching the tooltips failed.");
		}
	}

	void Shutdown(IPluginSelf* self)
	{
		// A RELOAD runs this on the game thread. At process exit it may not, and
		// then the rows go with the game's own widgets.
		if (self && self->hooks->Engine && self->hooks->Engine->IsGameThread && self->hooks->Engine->IsGameThread())
		{
			try
			{
				RemoveRows();
			}
			catch (...)
			{
				LOG_WARN("CodexTooltipHint: taking the rows out failed.");
			}
		}

		g_uiState.store(0, std::memory_order_relaxed);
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
