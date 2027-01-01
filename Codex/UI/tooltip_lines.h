#pragma once

#include "UI/pin_refusal.h"

#include <cctype>
#include <string>
#include <vector>

// Which lines Codex adds to the game's item tooltip, and what they say. No game
// or UI types, and nothing about where they are drawn, so it is tested on its own.
namespace CodexTooltipLines
{
	// What the pin click and the planner click would do on the tooltip's item.
	struct Answers
	{
		bool hasItem = false; // the tooltip names an item the clicks act on
		CodexPinRefusal::Reason pinRefused = CodexPinRefusal::Reason::None; // None: a click pins it
		bool plannerPage = false; // the planner has a page for it
	};

	struct Line
	{
		std::string text;
		std::string key; // as a player reads it
	};

	struct Lines
	{
		std::vector<Line> lines;
		std::string signature; // differs whenever shown lines must be filled again
	};

	inline bool SameBinding(const std::string& a, const std::string& b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
				return false;
		return true;
	}

	// A binding such as "Ctrl+RightMouseButton" as "Ctrl + Right Mouse".
	inline std::string KeyName(const std::string& binding)
	{
		std::string name;
		size_t from = 0;
		while (from < binding.size())
		{
			size_t plus = binding.find('+', from);
			if (plus == std::string::npos)
				plus = binding.size();
			std::string token = binding.substr(from, plus - from);
			from = plus + 1;
			if (token.empty())
				continue;
			for (const char* button : { "Right", "Left", "Middle" })
				if (SameBinding(token, std::string(button) + "MouseButton"))
					token = std::string(button) + " Mouse";
			if (!name.empty())
				name += " + ";
			name += token;
		}
		return name;
	}

	// The keys are the bindings as set; an empty one gives no line.
	inline Lines Build(const Answers& answers, const std::string& pinKey, const std::string& plannerKey)
	{
		Lines built;
		const auto add = [&](const char* text, const std::string& binding)
		{
			const std::string key = KeyName(binding);
			if (key.empty())
				return;
			built.lines.push_back({ text, key });
			built.signature += std::string(text) + '\t' + key + '\n';
		};

		if (!answers.hasItem)
			return built;
		// On one shared binding the pin click steps aside for the planner's.
		if (answers.pinRefused == CodexPinRefusal::Reason::None && !SameBinding(pinKey, plannerKey))
			add("Pin to Codex", pinKey);
		if (answers.plannerPage)
			add("Open in Planner", plannerKey);
		return built;
	}
}
