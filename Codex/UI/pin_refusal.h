#pragma once

#include <cctype>
#include <string>
#include <vector>

// Why a pin click made no pin, what the player is told about it, and how long
// the note stays on screen. No game or UI types, so it is tested on its own.
namespace CodexPinRefusal
{
	enum class Reason
	{
		None,            // not refused
		NoRecipe,        // nothing makes the item
		AlreadyPinned,   // a pin already makes it
		SlotsFull,       // every pin slot is in use
		NotLoaded,       // the recipe list is not ready
		Unreadable,      // the tooltip's item could not be read
		Ambiguous,       // its name or icon fits more than one item
		SeveralTooltips, // item tooltips for different items are open
		Failed,          // the pin was asked for and did not appear
		InventorySlot    // right-click there is the game's own; logged only
	};

	inline constexpr const char* kAlreadyPinnedTip = "Already pinned.";

	// Why every slot is in use. Saved pins with no recipe right now hold slots too.
	inline const char* FullTip(bool heldFillSlots, bool anyHeld)
	{
		if (heldFillSlots)
			return "All pin slots are in use by saved pins with no recipe right now. Use the Close all pins button on the Recipe tab.";
		return anyHeld
			? "All pin slots are in use, some by saved pins with no recipe right now. Unpin one, or hold Ctrl and click a pin's X button to close all."
			: "All pin slots are in use - unpin a recipe first.";
	}

	inline const char* LogReason(Reason reason)
	{
		switch (reason)
		{
		case Reason::NoRecipe:        return "no recipe makes it";
		case Reason::AlreadyPinned:   return "already pinned";
		case Reason::SlotsFull:       return "all pin slots are in use";
		case Reason::NotLoaded:       return "the recipes are not loaded yet";
		case Reason::Unreadable:      return "the item could not be read";
		case Reason::Ambiguous:       return "more than one item matches";
		case Reason::SeveralTooltips: return "several item tooltips are open";
		case Reason::Failed:          return "the pin could not be made";
		case Reason::InventorySlot:   return "inventory slot, where right-click is the game's own";
		default:                      return "";
		}
	}

	// True for a refusal the player is told about on screen.
	inline bool OnScreen(Reason reason)
	{
		return reason != Reason::None && reason != Reason::InventorySlot;
	}

	inline std::string ItemName(const std::string& name)
	{
		return name.empty() ? std::string("this item") : name;
	}

	// The on-screen note. The two flags only matter for SlotsFull.
	inline std::string NoteText(Reason reason, const std::string& name, bool heldFillSlots = false, bool anyHeld = false)
	{
		std::string why;
		switch (reason)
		{
		case Reason::NoRecipe:        why = "no recipe makes it"; break;
		case Reason::AlreadyPinned:   why = "already pinned"; break;
		case Reason::SlotsFull:
			why = FullTip(heldFillSlots, anyHeld);
			why[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(why[0])));
			break;
		case Reason::NotLoaded:       why = "recipes aren't loaded yet"; break;
		case Reason::Unreadable:      why = "the item couldn't be read"; break;
		case Reason::Ambiguous:       why = "more than one item matches it"; break;
		case Reason::SeveralTooltips: why = "more than one item tooltip is open"; break;
		case Reason::Failed:          why = "the pin couldn't be made"; break;
		default:                      return {};
		}
		return "Can't pin " + ItemName(name) + ": " + why;
	}

	// The note broken between words into lines no wider than maxWidth, as
	// `width` measures them. A single word wider than that keeps its own line.
	template <typename Width>
	std::vector<std::string> WrapWords(const std::string& text, float maxWidth, Width width)
	{
		std::vector<std::string> lines;
		std::string line;
		for (size_t start = 0; start < text.size();)
		{
			size_t end = text.find(' ', start);
			if (end == std::string::npos)
				end = text.size();
			const std::string word = text.substr(start, end - start);
			start = end + 1;
			if (word.empty())
				continue;
			if (line.empty())
				line = word;
			else if (width(line + " " + word) <= maxWidth)
				line += " " + word;
			else
			{
				lines.push_back(line);
				line = word;
			}
		}
		if (!line.empty())
			lines.push_back(line);
		return lines;
	}

	inline constexpr double kNoteSeconds = 2.0;
	inline constexpr double kNoteFadeSeconds = 0.5; // the last part of kNoteSeconds

	// The note's opacity this long after it appeared; 0 once it is over.
	inline float NoteAlpha(double age)
	{
		if (age >= kNoteSeconds)
			return 0.0f;
		const double left = kNoteSeconds - age;
		return left >= kNoteFadeSeconds ? 1.0f : static_cast<float>(left / kNoteFadeSeconds);
	}
}
