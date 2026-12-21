module;

#include <lua.hpp>

module dispatchers;

import std;

import hyprland.config;
import hyprland.desktop;
import hyprland.helpers;
import hyprland.layout;
import hyprland.managers;
import hyprland.plugins;
import hyprutils.memory;

import globals;

import wm.Layout;
import wm.Support.ComptimeString;
import wm.WindowManager;

using namespace wm;

using Config::Actions::ActionResult;
using Fullscreen::eFullscreenMode;
using Hyprutils::Memory::CWeakPointer;
namespace Config::Lua {
namespace Bindings {
using namespace Internal;
}
using namespace Bindings;
}

static bool push_opt_window_arg(lua_State *L, int idx, const char *fn_name)
{
	if (lua_isnoneornil(L, idx)) {
		lua_pushnil(L);
		return true;
	}
	if (auto sel = Config::Lua::windowSelectorFromLuaSelectorOrObject(L, idx, fn_name))
	    [[likely]] {
		lua_pushstring(L, sel->c_str());
		return true;
	}
	return false;
}

static int lua_wm_fullscreen_factory(lua_State *L)
{
	if (!lua_isstring(L, 1)) [[unlikely]] {
		return Config::Lua::configError(
		    L, "wm.fullscreen: expected a string \"maximized\", \"fullscreen\", or \"disabled\""
		);
	}

	const std::string_view mode_str = lua_tostring(L, 1);
	eFullscreenMode        mode;
	if (mode_str == "maximized") {
		mode = eFullscreenMode::FSMODE_MAXIMIZED;
	} else if (mode_str == "fullscreen") {
		mode = eFullscreenMode::FSMODE_FULLSCREEN;
	} else if (mode_str == "disabled") {
		mode = eFullscreenMode::FSMODE_NONE;
	} else [[unlikely]] {
		return Config::Lua::configError(
		    L, "wm.fullscreen: mode must be \"maximized\", \"fullscreen\", or \"disabled\""
		);
	}

	bool toggle = mode != eFullscreenMode::FSMODE_NONE;
	if (!lua_isnoneornil(L, 2)) {
		if (mode == eFullscreenMode::FSMODE_NONE) {
			return Config::Lua::configError(
			    L, "wm.fullscreen: toggle is not valid with \"disabled\""
			);
		}
		if (!lua_isboolean(L, 2)) [[unlikely]] {
			return Config::Lua::configError(L, "wm.fullscreen: toggle must be a boolean");
		}
		toggle = lua_toboolean(L, 2);
	}

	lua_pushinteger(L, static_cast<lua_Integer>(mode));
	lua_pushboolean(L, toggle);
	lua_pushcclosure(
	    L,
	    [](lua_State *L) {
		    return Config::Lua::checkResult(
		        L,
		        window_manager->fullscreen(
		            static_cast<eFullscreenMode>(lua_tointeger(L, lua_upvalueindex(1))),
		            lua_toboolean(L, lua_upvalueindex(2))
		        )
		    );
	    },
	    2
	);
	return 1;
}

static int lua_wm_move_window_factory(lua_State *L)
{
	if (!lua_istable(L, 1)) [[unlikely]] {
		return Config::Lua::configError(
		    L, "wm.move_window: expected a table { direction, window?, force_new_tile? }"
		);
	}

	auto dir_str = Config::Lua::tableOptStr(L, 1, "direction");
	if (!dir_str) [[unlikely]] {
		return Config::Lua::configError(L, "wm.move_window: missing required field \"direction\"");
	}
	Math::eDirection dir = Config::Lua::parseDirectionStr(*dir_str);
	if (dir == Math::DIRECTION_DEFAULT) [[unlikely]] {
		return Config::Lua::configError(L, "wm.move_window: invalid direction \"{}\"", *dir_str);
	}

	bool force_new_tile = Config::Lua::tableOptBool(L, 1, "force_new_tile").value_or(false);

	lua_pushinteger(L, static_cast<lua_Integer>(dir));
	lua_pushboolean(L, force_new_tile);
	lua_getfield(L, 1, "window");
	if (!push_opt_window_arg(L, -1, "wm.move_window")) [[unlikely]] {
		lua_pop(L, 3);
		return 0;
	}
	lua_remove(L, -2);
	lua_pushcclosure(
	    L,
	    [](lua_State *L) {
		    auto dir = static_cast<Math::eDirection>(lua_tointeger(L, lua_upvalueindex(1)));
		    bool force_new_tile = lua_toboolean(L, lua_upvalueindex(2));
		    auto opt_w          = Config::Lua::windowFromUpval(L, 3);
		    auto w = opt_w.value_or(Desktop::focusState()->window());
		    if (!w) [[unlikely]]
			    return Config::Lua::checkResult(L, move_window_dispatch(opt_w, dir, force_new_tile));

		    auto info_it        = window_manager->window_info_map.find(w.get());
		    bool has_info       = info_it != window_manager->window_info_map.end();
		    bool was_tiled_info = has_info && !info_it->second.floating && w->isFloating();
		    bool is_fs          = Fullscreen::controller()->getFullscreenModes(w).internal
		                          != eFullscreenMode::FSMODE_NONE;
		    if (is_fs || has_info) {
			    std::optional<ScopedPendingInsert> pending;
			    if (was_tiled_info) {
				    if (auto target = w->layoutTarget())
					    pending.emplace(target, dir);
			    }
			    auto res = window_manager->fullscreen(eFullscreenMode::FSMODE_NONE, false, w);
			    if (was_tiled_info || !res)
				    return Config::Lua::checkResult(L, res);
		    }
		    return Config::Lua::checkResult(
		        L, move_window_dispatch(std::optional<PHLWINDOW>{w}, dir, force_new_tile)
		    );
	    },
	    3
	);
	return 1;
}

template <ActionResult (*Fn)(Math::eDirection), ComptimeString Name>
static int lua_wm_dir_factory(lua_State *L)
{
	if (!lua_isstring(L, 1)) [[unlikely]] {
		static constexpr auto err = Name + ": expected a direction string";
		return Config::Lua::configError(L, err.str);
	}
	std::string_view dir_str = lua_tostring(L, 1);
	Math::eDirection dir     = Config::Lua::parseDirectionStr(std::string{dir_str});
	if (dir == Math::DIRECTION_DEFAULT) [[unlikely]] {
		return Config::Lua::configError(L, "{}: invalid direction \"{}\"", Name.str, dir_str);
	}

	lua_pushinteger(L, static_cast<lua_Integer>(dir));
	lua_pushcclosure(
	    L,
	    [](lua_State *L) {
		    auto dir = static_cast<Math::eDirection>(lua_tointeger(L, lua_upvalueindex(1)));
		    return Config::Lua::checkResult(L, Fn(dir));
	    },
	    1
	);
	return 1;
}

template <ActionResult (*Fn)(const std::optional<PHLWINDOW> &), ComptimeString Name>
static int lua_wm_opt_window_factory(lua_State *L)
{
	if (!push_opt_window_arg(L, 1, Name.str)) [[unlikely]]
		return 0;
	lua_pushcclosure(
	    L,
	    [](lua_State *L) {
		    return Config::Lua::checkResult(L, Fn(Config::Lua::windowFromUpval(L, 1)));
	    },
	    1
	);
	return 1;
}

template <
    ActionResult (WindowManager::*Method)(const char *, const char *),
    ComptimeString Name>
static int lua_wm_dispatch_factory(lua_State *L)
{
	if (!lua_isstring(L, 1) || !lua_isstring(L, 2)) [[unlikely]] {
		static constexpr auto err = Name + ": expected two strings (app_id, command)";
		return Config::Lua::configError(L, err.str);
	}
	lua_pushvalue(L, 1);
	lua_pushvalue(L, 2);
	lua_pushcclosure(
	    L,
	    [](lua_State *L) {
		    return Config::Lua::checkResult(
		        L,
		        ((*window_manager).*Method)(
		            lua_tostring(L, lua_upvalueindex(1)), lua_tostring(L, lua_upvalueindex(2))
		        )
		    );
	    },
	    2
	);
	return 1;
}

static ActionResult swap_tile_active_dispatch(Math::eDirection dir)
{ return swap_tile_dispatch(dir); }

static ActionResult focus_next_in_tile_dispatch(const std::optional<PHLWINDOW> &w)
{ return focus_in_tile_dispatch(w, true); }

static ActionResult focus_prev_in_tile_dispatch(const std::optional<PHLWINDOW> &w)
{ return focus_in_tile_dispatch(w, false); }

bool register_dispatchers(void *handle)
{
	return HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "focus_or_exec",
	           lua_wm_dispatch_factory<&WindowManager::focus_or_exec, "wm.focus_or_exec">
	       )
	       && HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "move_or_exec",
	           lua_wm_dispatch_factory<&WindowManager::move_or_exec, "wm.move_or_exec">
	       )
	       && HyprlandAPI::addLuaFunction(handle, "wm", "fullscreen", lua_wm_fullscreen_factory)
	       && HyprlandAPI::addLuaFunction(
	           handle, "wm", "focus", lua_wm_dir_factory<&focus_dispatch, "wm.focus">
	       )
	       && HyprlandAPI::addLuaFunction(handle, "wm", "move_window", lua_wm_move_window_factory)
	       && HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "swap_tile",
	           lua_wm_dir_factory<&swap_tile_active_dispatch, "wm.swap_tile">
	       )
	       && HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "focus_next_in_tile",
	           lua_wm_opt_window_factory<&focus_next_in_tile_dispatch, "wm.focus_next_in_tile">
	       )
	       && HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "focus_prev_in_tile",
	           lua_wm_opt_window_factory<&focus_prev_in_tile_dispatch, "wm.focus_prev_in_tile">
	       )
	       && HyprlandAPI::addLuaFunction(
	           handle,
	           "wm",
	           "toggle_container_layout",
	           lua_wm_opt_window_factory<
	               &toggle_container_layout_dispatch,
	               "wm.toggle_container_layout">
	       );
}
