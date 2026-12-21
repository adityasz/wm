import std;

import hyprland.config;
import hyprland.plugins;
import hyprland.render;

import wm.Layout;
import wm.Support.Utils;
import wm.WindowManager;

import dispatchers;
import globals;
import hooks;
import listeners;

using namespace wm;

static void *plugin_handle = nullptr;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type-c-linkage"
// Return type is as per Hyprland documentation.
extern "C" [[gnu::visibility("default")]] std::string pluginAPIVersion() { return "0.2"; }

// Return type is equivalent to the return type mentioned in Hyprland
// documentation (which is of the form `using identifier = (anonymous struct)`
// instead of `struct identifier {}` for some reason).
extern "C" [[gnu::visibility("default")]]
std::tuple<std::string, std::string, std::string, std::string> pluginInit(void *handle)
#pragma GCC diagnostic pop
{
#ifndef UNSAFE_SKIP_HASH_CHECK
	auto compositor_hash = __hyprland_api_get_hash();
	auto client_hash     = __hyprland_api_get_client_hash();
	if (std::strcmp(compositor_hash, client_hash)) [[unlikely]] {
		abort_init<"Version mismatch (headers ver = {} != {} = running ver)">(
		    handle, compositor_hash, client_hash
		);
	}
#endif

	if (Config::mgr()->type() != Config::CONFIG_LUA) [[unlikely]]
		abort_init<"legacy config is not supported">(handle);

	window_manager.emplace(WindowManagerConfig{handle});

	register_listeners();
	if (!register_dispatchers(handle)) [[unlikely]]
		abort_init<"failed to register dispatchers">(handle);
	if (!register_hooks(handle)) [[unlikely]]
		abort_init<"failed to register hooks">(handle);
	if (!register_layout(handle)) [[unlikely]]
		abort_init<"failed to register layout">(handle);

	plugin_handle = handle;

	HyprlandAPI::reloadConfig();

	return {"wm", "a plugin that does a whole bunch of stuff", "Aditya", "0.1"};
}

extern "C" [[gnu::visibility("default")]] void pluginExit()
{
	if (plugin_handle)
		unregister_layout(plugin_handle);
	g_pHyprRenderer->m_context.m_pass.removeAllOfType(AppSwitcherPassElement::pass_name);
}
