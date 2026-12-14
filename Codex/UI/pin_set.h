#pragma once

// The pinned recipes as they are saved in the config: one config value per
// slot (PinnedRecipe1..8), each holding the recipe's key (its asset name,
// which survives a game update where a runtime pointer does not). The loader's
// config table keeps 255 characters per value, so one value per pin cannot
// lose a pin the way a single joined string could. No ImGui, no game, so it
// can be tested on its own.
//
// A saved pin whose recipe the game does not list is "held": it has no window,
// but it keeps its slot, its place in the order and what was saved with it
// until a recipe matches or the player closes every pin.

#include "pin_layout.h"

#include <algorithm>
#include <string>
#include <vector>

namespace CodexPinSet
{
	constexpr char kSeparator = ';';

	// The most characters one config value holds (the loader's table is 256
	// bytes with the terminator).
	constexpr size_t kMaxValueLen = 255;

	// The keys laid out one per slot, in pin order, `slotCount` slots long; the
	// slots after the last key are empty. A key that is empty, or longer than a
	// value can hold, is skipped (it could not be read back whole), and so is
	// every key past the last slot. Real asset names are neither empty nor long.
	inline std::vector<std::string> ToSlots(const std::vector<std::string>& keys, int slotCount)
	{
		std::vector<std::string> slots;
		for (const std::string& key : keys)
		{
			if (static_cast<int>(slots.size()) >= slotCount)
				break;
			if (key.empty() || key.size() > kMaxValueLen)
				continue;
			slots.push_back(key);
		}
		slots.resize(slotCount > 0 ? slotCount : 0);
		return slots;
	}

	// The keys in the slots, in slot order: blank slots and repeats (in any
	// case) are dropped (a hand-edited file may have either) and spaces around a
	// key are trimmed.
	inline std::vector<std::string> FromSlots(const std::vector<std::string>& slots)
	{
		std::vector<std::string> keys;
		for (const std::string& slot : slots)
		{
			size_t first = 0, last = slot.size();
			while (first < last && (slot[first] == ' ' || slot[first] == '\t'))
				++first;
			while (last > first && (slot[last - 1] == ' ' || slot[last - 1] == '\t'))
				--last;

			const std::string key = slot.substr(first, last - first);
			if (!key.empty() && std::none_of(keys.begin(), keys.end(),
					[&](const std::string& other) { return CodexSearchRows::SameName(key, other); }))
				keys.push_back(key);
		}
		return keys;
	}

	// The keys in a ";"-joined text, in order, at most `maxKeys` of them, as
	// FromSlots reads them. Only the old single-value save is in this form.
	inline std::vector<std::string> Parse(const char* text, int maxKeys)
	{
		std::vector<std::string> pieces;
		if (!text)
			return pieces;

		const std::string all = text;
		size_t from = 0;
		while (from <= all.size())
		{
			size_t end = all.find(kSeparator, from);
			if (end == std::string::npos)
				end = all.size();
			pieces.push_back(all.substr(from, end - from));
			from = end + 1;
		}

		std::vector<std::string> keys = FromSlots(pieces);
		if (static_cast<int>(keys.size()) > maxKeys)
			keys.resize(maxKeys > 0 ? maxKeys : 0);
		return keys;
	}

	// The slots to start from. The first pin save kept every pin in one value,
	// "PinnedRecipes", joined with ";". If no slot holds a pin yet and that old
	// value does, the pins in it become the slots, and `migrated` is set so the
	// caller can empty the old value; otherwise the slots stand as they are.
	// Pins past the 255th character of the old value were cut off when it was
	// saved, and a half key at the end simply fails to match a recipe.
	inline std::vector<std::string> Migrate(const std::vector<std::string>& slots, const char* legacy,
		int slotCount, bool& migrated)
	{
		migrated = false;
		if (!FromSlots(slots).empty())
			return slots;

		const std::vector<std::string> old = Parse(legacy, slotCount);
		if (old.empty())
			return slots;

		migrated = true;
		return ToSlots(old, slotCount);
	}

	// A held pin. `Spot` is its ungrouped position; `before` is how many of the
	// pins that are up come before it in the saved order. A list of held pins is
	// in saved order.
	template <class Spot>
	struct Held
	{
		std::string key;
		bool        collapsed = false;
		Spot        spot{};
		int         before = 0;
	};

	// The values of the pins that are up (`up`) and of the held ones (`own`, one
	// per held pin) in saved order, at most `slotCount`. Values in `up` past the
	// pins that are up follow the held ones.
	template <class Values, class Spot>
	Values Interleave(const Values& up, const Values& own, const std::vector<Held<Spot>>& held, size_t slotCount)
	{
		Values out;
		size_t u = 0, h = 0;
		while (out.size() < slotCount && (u < up.size() || h < held.size()))
		{
			if (h < held.size() && (u >= up.size() || static_cast<size_t>(held[h].before) + h <= out.size()))
				out.push_back(own[h++]);
			else
				out.push_back(up[u++]);
		}
		return out;
	}

	// The reverse, for values read by saved slot: each held pin takes its spot,
	// and the rest are returned in order.
	template <class Spot>
	std::vector<Spot> TakeSpots(const std::vector<Spot>& saved, std::vector<Held<Spot>>& held)
	{
		std::vector<Spot> up;
		size_t h = 0;
		for (size_t slot = 0; slot < saved.size(); ++slot)
		{
			if (h < held.size() && static_cast<size_t>(held[h].before) + h == slot)
				held[h++].spot = saved[slot];
			else
				up.push_back(saved[slot]);
		}
		return up;
	}

	// The pin that was up at `index` is gone.
	template <class Spot>
	void Unpinned(std::vector<Held<Spot>>& held, int index)
	{
		for (Held<Spot>& pin : held)
		{
			if (pin.before > index)
				--pin.before;
		}
	}

	// Takes out the held pins that `matches` accepts, in saved order; they go
	// after the `upCount` pins already up.
	template <class Spot, class Matches>
	std::vector<Held<Spot>> Revive(std::vector<Held<Spot>>& held, int upCount, Matches matches)
	{
		std::vector<Held<Spot>> back, rest;
		for (Held<Spot>& pin : held)
		{
			if (matches(pin))
			{
				back.push_back(pin);
				continue;
			}
			// With no pin up, the ones coming back keep their place around it.
			if (upCount == 0)
				pin.before = static_cast<int>(back.size());
			rest.push_back(pin);
		}
		held = rest;
		return back;
	}

	// A pin Revive took out that could not be pinned goes back to its place,
	// with `index` pins up before it.
	template <class Spot>
	void Rehold(std::vector<Held<Spot>>& held, Held<Spot> pin, int index)
	{
		const auto at = std::find_if(held.begin(), held.end(),
			[&](const Held<Spot>& other) { return other.before > index; });
		// The later ones were counting it among the pins up.
		for (auto it = at; it != held.end(); ++it)
			--it->before;
		pin.before = index;
		held.insert(at, pin);
	}
}
