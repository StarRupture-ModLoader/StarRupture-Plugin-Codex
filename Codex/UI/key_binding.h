#pragma once

#include "Plugin Core/Helpers/plugin_helpers.h"

#include <string>

// One keybind of Codex's own, which remembers the name it was registered under:
// it can be bound again when the setting changes and unregistered exactly. The
// loader's own rebind misses a key set after an empty one.
class KeyBinding
{
public:
	explicit KeyBinding(PluginKeybindCallback callback) : m_callback(callback) {}

	// Registers combo in place of the one bound before; an empty one only
	// unregisters. Every Codex key acts on the press alone.
	void Bind(const char* combo)
	{
		IPluginHooks* hooks = GetHooks();
		if (!hooks || !hooks->Input)
			return;

		if (!m_bound.empty())
			hooks->Input->UnregisterKeybindByName(m_bound.c_str(), EModKeyEvent::Pressed, m_callback);
		m_bound = combo ? combo : "";
		if (!m_bound.empty())
		{
			LOG_DEBUG("Codex: registering keybind '%s'", m_bound.c_str());
			hooks->Input->RegisterKeybindByName(m_bound.c_str(), EModKeyEvent::Pressed, m_callback);
		}
	}

	void Unbind() { Bind(""); }

private:
	PluginKeybindCallback m_callback;
	std::string m_bound;
};
