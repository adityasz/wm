/**
 * Hyprland keeps floating windows always on top. This is strictly worse than
 * having something like `CWindow::m_alwaysOnTop`: (1) a setting like
 * `general.floating_always_on_top = true` can be used to set
 * `CWindow::m_alwaysOnTop` to true for all floating windows at launch to get
 * the existing behavior, and (2) it is trivial to see that there exist use
 * cases where a floating window should render behind a tiled window.
 *
 * I don't see a reason to implement `CWindow::m_alwaysOnTop`-like functionality
 * in this plugin since Hyprland code is ugly and unstable, and I want as little
 * maintenance as possible. So, `CWindow::m_pinned` serves as a close enough
 * (but semantically different) workaround for when I want a window above all
 * others.
 *
 * Functions that render windows and handle mouse input are hooked so that
 * windows render the way they are supposed to render.
 */

module hooks;

import std;

import hyprland.config;
import hyprland.desktop;
import hyprland.event;
import hyprland.globals;
import hyprland.helpers;
import hyprland.layout;
import hyprland.managers;
import hyprland.plugins;
import hyprland.render;
import hyprland.state;
import hyprland.workspace;
import hyprutils.math;
import hyprutils.memory;

import globals;

using std::uint16_t;
using Config::Actions::ActionResult;
using Config::Actions::eTogglableAction;
using Fullscreen::eFullscreenMode;
using Hyprutils::Math::CBox, Hyprutils::Math::Vector2D;

template <typename Self>
concept HookImpl = requires {
	{ Self::name } -> std::convertible_to<const char *>;
	requires std::is_pointer_v<decltype(&Self::fn)>;
};

template <typename Self>
struct Hook {
	static inline CFunctionHook *hook = nullptr;

	static bool install(void *handle)
	    requires HookImpl<Self>
	{
		auto fns = HyprlandAPI::findFunctionsByName(handle, Self::name);
		if (fns.empty()) [[unlikely]]
			return false;
		void *addr = nullptr;
		if constexpr (requires { Self::match; }) {
			for (const auto &f : fns) {
				if (Self::match(f.demangled)) {
					if (addr) [[unlikely]]
						return false;
					addr = f.address;
				}
			}
		} else {
			addr = fns.front().address;
		}
		if (!addr) [[unlikely]]
			return false;
		hook = HyprlandAPI::createFunctionHook(handle, addr, reinterpret_cast<void *>(&Self::fn));
		return hook && hook->hook();
	}

	template <typename... Args>
	static auto original(Args &&...args)
	    requires HookImpl<Self>
	{
		using src_type = decltype(&Self::fn);
		return (reinterpret_cast<src_type>(hook->m_original))(std::forward<Args>(args)...);
	}
};

namespace hooks {

struct Config_Actions_closeWindow : Hook<Config_Actions_closeWindow> {
	static constexpr auto name = "closeWindow";

	static ActionResult fn(std::optional<PHLWINDOW> w)
	{
		if (window_manager->is_app_switcher_active()) {
			for (const auto &window : window_manager->app_switcher.selected_windows())
				auto _ = original(window.lock());
			return {};
		}
		return original(w);
	}
};

struct CFullscreenController_setWindowFullscreenModeInternal
    : Hook<CFullscreenController_setWindowFullscreenModeInternal> {
	static constexpr auto name = "setWindowFullscreenModeInternal";

	static void
	fn(Fullscreen::CFullscreenController     *thisptr,
	   const PHLWINDOW                        window,
	   const eFullscreenMode                  mode,
	   bool                                   layoutAware,
	   Fullscreen::eFullscreenMutationContext context)
	{
		// Guard against Hyprland's re-entrant FSMODE_NONE call when fullscreening
		// another window on the same workspace, so the displaced window keeps its
		// fullscreen geometry and remembered fullscreen mode.
		static bool in_fullscreen_transition = false;
		if (in_fullscreen_transition
		    || !window
		    || !window->m_isMapped
		    || !window->m_monitor
		    || !window->m_workspace) {
			original(thisptr, window, mode, layoutAware, context);
			return;
		}
		struct Guard {
			bool &b;
			~Guard() { b = false; }
		};
		in_fullscreen_transition = true;
		Guard guard{in_fullscreen_transition};

		if (thisptr->getFullscreenModes(window).internal == mode) {
			original(thisptr, window, mode, layoutAware, context);
			return;
		}
		if (mode != eFullscreenMode::FSMODE_NONE) {
			window_manager->on_before_fullscreen(window, mode, layoutAware);
			original(thisptr, window, mode, false, context);
			return;
		}
		original(thisptr, window, mode, layoutAware, context);
		window_manager->on_after_unfullscreen(window);
	}
};

#ifdef BETTER_FLOATING_BEHAVIOR
static bool is_pinned(const PHLWINDOW &w)
{
	return (std::to_underlying(w->m_state.value())
	        & std::to_underlying(Desktop::View::eWindowState::WINDOW_STATE_PINNED))
	       != 0;
}

static bool shud_i_render_tha_windo(
    Render::IHyprRenderer *thisptr,
    const PHLWINDOW       &w,
    const PHLWORKSPACE    &pWorkspace,
    const PHLMONITOR      &pMonitor,
    Render::eSceneMode     mode
)
{
	if (w->isHidden() || !w->m_isMapped)
		return false;

	if (is_pinned(w))
		return false;

	const bool is_special = pWorkspace->type() == Workspace::eWorkspaceType::SPECIAL;

	// some things may force us to ignore the special/not special disparity
	const bool IGNORE_SPECIAL_CHECK = w->presentation().movingFromMonitor()
	                                  && (w->m_workspace && !w->m_workspace->visible());

	if (!IGNORE_SPECIAL_CHECK && is_special != w->onSpecialWorkspace())
		return false;

	if (w->isFloating() && is_special && w->m_monitor != pWorkspace->m_monitor) {
		return false; // special on another are rendered as a part of the base pass
	}

	if (!thisptr->shouldRenderWindowInScene(w, pMonitor, pWorkspace, mode))
		return false;

	return true;
}

struct IHyprRenderer_renderWorkspaceWindows : Hook<IHyprRenderer_renderWorkspaceWindows> {
	static constexpr auto name = "renderWorkspaceWindows";
	static bool           match(std::string_view demangled)
	{
		return demangled.contains("renderWorkspaceWindows(")
		       && demangled.contains("Render::eSceneMode");
	}

	static void
	fn(Render::IHyprRenderer  *thisptr,
	   Render::CRenderContext &ctx,
	   PHLMONITOR              pMonitor,
	   PHLWORKSPACE            pWorkspace,
	   const Time::steady_tp  &time,
	   Render::eSceneMode      mode)
	{
		Event::bus()->m_events.render.stage.emit(
		    Event::SRenderStageEvent{
		        .stage   = RENDER_PRE_WINDOWS,
		        .monitor = pMonitor,
		        .context = std::ref(ctx),
		    }
		);

		for (const auto &w : Desktop::windowState()->windows()) {
			if (!shud_i_render_tha_windo(thisptr, w, pWorkspace, pMonitor, mode))
				continue;
			thisptr->renderWindow(
			    ctx,
			    w,
			    pMonitor,
			    w->presentation().renderPresentation(mode),
			    time,
			    true,
			    Render::RENDER_PASS_ALL
			);
		}

		// z-order is wrong, but there usually aren't enough fading out windows to notice this
		// the alternative is to "fork" one more function, which is not worth it
		thisptr->renderFadeouts(
		    ctx, pMonitor, Desktop::FADEOUT_PLANE_WINDOW_TILED, pWorkspace, mode
		);
		thisptr->renderFadeouts(
		    ctx, pMonitor, Desktop::FADEOUT_PLANE_WINDOW_FLOATING, pWorkspace, mode
		);
	}
};

struct IHyprRenderer_renderWorkspaceWindowsFullscreen
    : Hook<IHyprRenderer_renderWorkspaceWindowsFullscreen> {
	static constexpr auto name = "renderWorkspaceWindowsFullscreen";
	static bool           match(std::string_view demangled)
	{
		return demangled.contains("renderWorkspaceWindowsFullscreen(")
		       && demangled.contains("Render::eSceneMode");
	}

	// The following treats Desktop::windowState()->windows() to be in z-order. Any window
	// below a fullscreen window is rendered only if it would be visible, and all
	// windows above a fullscreen window are always rendered.
	//
	// There may be ways to prevent windows below fullscreen windows from being
	// rendered, I don't care enough to respect them.
	static void
	fn(Render::IHyprRenderer  *thisptr,
	   Render::CRenderContext &ctx,
	   PHLMONITOR              pMonitor,
	   PHLWORKSPACE            pWorkspace,
	   const Time::steady_tp  &time,
	   Render::eSceneMode      mode)
	{
		const auto &windows = Desktop::windowState()->windows();
		auto        it      = std::ranges::find_if(windows, [&](const auto &w) {
			return w->m_workspace == pWorkspace
			       && Fullscreen::controller()->isFullscreen(w)
			       && shud_i_render_tha_windo(thisptr, w, pWorkspace, pMonitor, mode);
		});

		if (it == windows.end()) [[unlikely]] {
			// does happen in the original (upstream) code
			return thisptr->renderWorkspaceWindows(ctx, pMonitor, pWorkspace, time, mode);
		}

		Event::bus()->m_events.render.stage.emit(
		    Event::SRenderStageEvent{
		        .stage   = RENDER_PRE_WINDOWS,
		        .monitor = pMonitor,
		        .context = std::ref(ctx),
		    }
		);

		auto fullscreen_idx = std::distance(windows.begin(), it);

		if ((*it)->presentation().alphaTotal() < 1.0f
		    || ((*it)->sizeAnimation() && (*it)->sizeAnimation()->isBeingAnimated())
		    || ((*it)->positionAnimation() && (*it)->positionAnimation()->isBeingAnimated())) {
			// windows below fullscreen window will be visible
			for (const auto &w :
			     windows
			         | std::views::take(fullscreen_idx)
			         | std::views::filter([&](const auto &w) {
				           return shud_i_render_tha_windo(thisptr, w, pWorkspace, pMonitor, mode);
			           })) {
				thisptr->renderWindow(
				    ctx,
				    w,
				    pMonitor,
				    w->presentation().renderPresentation(mode),
				    time,
				    true,
				    Render::RENDER_PASS_ALL
				);
			}
		} else {
			for (const auto &w :
			     windows
			         | std::views::take(fullscreen_idx)
			         | std::views::filter([&](const auto &w) {
				           return shud_i_render_tha_windo(thisptr, w, pWorkspace, pMonitor, mode);
			           })) {
				// this also hides floating windows behind a maximized window that lie
				// outside its bounds, e.g., a floating window covering some part of
				// waybar: not an issue for me.
				if (w->m_workspace != pWorkspace) {
					// when switching from one workspace to another, windows on
					// other workspaces still need to be rendered
					thisptr->renderWindow(
					    ctx,
					    w,
					    pMonitor,
					    w->presentation().renderPresentation(mode),
					    time,
					    true,
					    Render::RENDER_PASS_ALL
					);
				}
			}
		}

		thisptr->renderWindow(
		    ctx,
		    *it,
		    pMonitor,
		    (*it)->presentation().renderPresentation(mode),
		    time,
		    Fullscreen::controller()->getFullscreenModes(pWorkspace).internal
		        != eFullscreenMode::FSMODE_FULLSCREEN,
		    Render::RENDER_PASS_ALL
		);

		for (const auto &w :
		     windows
		         | std::views::drop(fullscreen_idx + 1)
		         | std::views::filter([&](const auto &w) {
			           return shud_i_render_tha_windo(thisptr, w, pWorkspace, pMonitor, mode);
		           })) {
			thisptr->renderWindow(
			    ctx,
			    w,
			    pMonitor,
			    w->presentation().renderPresentation(mode),
			    time,
			    true,
			    Render::RENDER_PASS_ALL
			);
		}

		// z-order is wrong, but there usually aren't enough fading out windows to notice this
		// the alternative is to "fork" one more function, which is not worth it
		thisptr->renderFadeouts(
		    ctx, pMonitor, Desktop::FADEOUT_PLANE_WINDOW_TILED, pWorkspace, mode
		);
		thisptr->renderFadeouts(
		    ctx, pMonitor, Desktop::FADEOUT_PLANE_WINDOW_FLOATING, pWorkspace, mode
		);
		thisptr->renderFadeouts(
		    ctx, pMonitor, Desktop::FADEOUT_PLANE_WINDOW_OVER_FULLSCREEN, pWorkspace, mode
		);
	}
};

struct Desktop_CViewHitTester_windowAtInternal : Hook<Desktop_CViewHitTester_windowAtInternal> {
	static constexpr auto name = "windowAtInternal";
	static bool           match(std::string_view demangled)
	{ return demangled.contains("CViewHitTester::windowAtInternal("); }

	static PHLWINDOW
	fn(const Desktop::CViewHitTester *thisptr,
	   const Vector2D                &pos,
	   uint16_t                       properties,
	   PHLWINDOW                      ignoreWindow,
	   PHLWORKSPACE                   workspace)
	// clang-format off
	{
	    const auto PMONITOR = workspace ? workspace->m_monitor.lock() : State::monitorState()->query().vec(pos).run();
	    if (!PMONITOR)
	        return nullptr;

	    static auto PRESIZEONBORDER       = CConfigValue<Config::INTEGER>("general:resize_on_border");
	    static auto PBORDERSIZE           = CConfigValue<Config::INTEGER>("general:border_size");
	    static auto PBORDERGRABEXTEND     = CConfigValue<Config::INTEGER>("general:extend_border_grab_area");
	    static auto PSPECIALFALLTHRU      = CConfigValue<Config::INTEGER>("input:special_fallthrough");
	    static auto PMODALPARENTBLOCKING  = CConfigValue<Config::INTEGER>("general:modal_parent_blocking");
	    static auto PFOLLOWMOUSESHRINK    = CConfigValue<Config::INTEGER>("input:follow_mouse_shrink");
	    const auto  BORDER_GRAB_AREA      = *PRESIZEONBORDER ? *PBORDERSIZE + *PBORDERGRABEXTEND : 0;
	    const bool  ONLY_PRIORITY         = properties & Desktop::View::FOCUS_PRIORITY;
	    const bool  DO_FOLLOW_MOUSE_CHECK = properties & Desktop::View::FOLLOW_MOUSE_CHECK;
	    const auto  HITBOX_SHRINK         = DO_FOLLOW_MOUSE_CHECK ? *PFOLLOWMOUSESHRINK : 0;
	    const auto  LASTFOCUSED           = Desktop::focusState()->window();
	    const auto& WINDOWS               = thisptr->m_tracker.windows();

	    const auto  isShadowedByModal = [](PHLWINDOW w) -> bool { return *PMODALPARENTBLOCKING && !w->backend().isX11() && w->backend().traits().hasModalChild; };

	    // pinned windows on top of floating regardless
	    if (properties & Desktop::View::ALLOW_FLOATING) {
	        for (auto const& w : WINDOWS | std::views::reverse) {
	            if (ONLY_PRIORITY && !w->priorityFocus())
	                continue;

	            if (w->mapped() && w->acceptsInput() && !w->shouldntFocus() && is_pinned(w) &&
	                !w->m_ruleApplicator->noFocus().valueOrDefault() && w != ignoreWindow && !isShadowedByModal(w)) {
	                const auto BB  = w->getWindowBoxUnified(properties);
	                CBox       box = BB.copy().expand(!w->backend().traits().overrideRedirect ? BORDER_GRAB_AREA : 0);
	                if (HITBOX_SHRINK > 0 && w != LASTFOCUSED)
	                    box = box.copy().expand(-HITBOX_SHRINK);
	                if (box.containsPoint(pos))
	                    return w;

	                if (!w->backend().isX11()) {
	                    if (w->hasPopupAt(pos))
	                        return w;
	                }
	            }
	        }
	    }

	    auto windowForWorkspace = [&](bool special) -> PHLWINDOW {
	        const auto PWORKSPACE = workspace ? workspace : special ? PMONITOR->m_activeSpecialWorkspace : PMONITOR->m_activeWorkspace;

	        // for windows, we need to check their extensions too, first.
	        for (auto const& w : WINDOWS | std::views::reverse) {
	            if (ONLY_PRIORITY && !w->priorityFocus())
	                continue;

	            if (special != w->onSpecialWorkspace())
	                continue;

	            if (!w->m_workspace)
	                continue;

	            if (!w->backend().isX11() && w->mapped() && w->m_workspace == PWORKSPACE && w->acceptsInput() && !w->shouldntFocus() &&
	                !w->m_ruleApplicator->noFocus().valueOrDefault() && w != ignoreWindow && !isShadowedByModal(w)) {
	                if (w->hasPopupAt(pos))
	                    return w;
	            }
	        }

	        for (auto const& w : WINDOWS | std::views::reverse) {
	            if (ONLY_PRIORITY && !w->priorityFocus())
	                continue;

	            if (special != w->onSpecialWorkspace())
	                continue;

	            if (!w->m_workspace)
	                continue;

	            if (w->mapped() && w->m_workspace == PWORKSPACE && w->acceptsInput() && !w->shouldntFocus() && !w->m_ruleApplicator->noFocus().valueOrDefault() &&
	                w != ignoreWindow && !isShadowedByModal(w)) {
	                const bool isFullscreen = Fullscreen::controller()->hasFullscreen(PWORKSPACE) && Fullscreen::controller()->getFullscreenWindow(PWORKSPACE) == w;
	                CBox box = (w->isFloating() || isFullscreen || (properties & Desktop::View::USE_PROP_TILED))
	                            ? w->getWindowBoxUnified(properties)
	                            : w->layoutBox();
	                if ((properties & Desktop::View::INPUT_EXTENTS) && BORDER_GRAB_AREA > 0 && !w->backend().traits().overrideRedirect) {
	                    const auto WORKAREA                    = PWORKSPACE->space()->workArea();
	                    auto       isWindowCloseToWorkAreaEdge = [&](const Math::eDirection dir) -> bool {
	                        constexpr double STICK_THRESHOLD = 2.0; // This constant is taken from isAdjacent in CWindowQuery::inDirection
	                        double           aEdge           = -1;
	                        double           bEdge           = -1;

	                        switch (dir) {
	                            case Math::DIRECTION_LEFT:
	                                aEdge = WORKAREA.x;
	                                bEdge = box.x;
	                                break;
	                            case Math::DIRECTION_RIGHT:
	                                aEdge = WORKAREA.x + WORKAREA.width;
	                                bEdge = box.x + box.width;
	                                break;
	                            case Math::DIRECTION_UP:
	                                aEdge = WORKAREA.y;
	                                bEdge = box.y;
	                                break;
	                            case Math::DIRECTION_DOWN:
	                                aEdge = WORKAREA.y + WORKAREA.height;
	                                bEdge = box.y + box.height;
	                                break;
	                            default: break;
	                        }
	                        const double delta = aEdge - bEdge;
	                        return std::abs(delta) < STICK_THRESHOLD;
	                    };

	                    if (isWindowCloseToWorkAreaEdge(Math::eDirection::DIRECTION_LEFT)) {
	                        box.x -= BORDER_GRAB_AREA;
	                        box.width += BORDER_GRAB_AREA;
	                    }

	                    if (isWindowCloseToWorkAreaEdge(Math::eDirection::DIRECTION_RIGHT))
	                        box.width += BORDER_GRAB_AREA;

	                    if (isWindowCloseToWorkAreaEdge(Math::eDirection::DIRECTION_UP)) {
	                        box.y -= BORDER_GRAB_AREA;
	                        box.height += BORDER_GRAB_AREA;
	                    }

	                    if (isWindowCloseToWorkAreaEdge(Math::eDirection::DIRECTION_DOWN))
	                        box.height += BORDER_GRAB_AREA;
	                }
	                if (HITBOX_SHRINK > 0 && w != LASTFOCUSED)
	                    box = box.copy().expand(-HITBOX_SHRINK);
	                if (box.containsPoint(pos)) {
	                    // Gemini says this is important I don't have X11 apps to verify
	                    if (w->backend().isX11()) {
	                        const auto TRAITS = w->backend().traits();
	                        if (TRAITS.overrideRedirect && !TRAITS.wantsFocus)
	                            return Desktop::focusState()->window();
	                    }
	                    return w;
	                }
	            }
	        }

	        return nullptr;
	    };

	    if (workspace)
	        return windowForWorkspace(workspace->type() == Workspace::eWorkspaceType::SPECIAL);

	    // special workspace
	    if (PMONITOR->m_activeSpecialWorkspace && !*PSPECIALFALLTHRU)
	        return windowForWorkspace(true);

	    if (PMONITOR->m_activeSpecialWorkspace) {
	        const auto PWINDOW = windowForWorkspace(true);

	        if (PWINDOW)
	            return PWINDOW;
	    }

	    return windowForWorkspace(false);
	}
	// clang-format on
};
#endif

#ifdef BETTER_DRAG_BEHAVIOR
struct CDragStateController_updateDragWindow : Hook<CDragStateController_updateDragWindow> {
	static constexpr auto name = "updateDragWindow";

	static bool fn(Layout::Supplementary::CDragStateController *thisptr)
	{
		if (thisptr->dragThresholdReached()) {
			if (auto target = thisptr->target()) {
				if (auto window = target->window()) {
					if (auto it = window_manager->window_info_map.find(window.get());
					    it != window_manager->window_info_map.end()
					    && it->second.mode != eFullscreenMode::FSMODE_NONE) {
						auto mouse_coords = g_pInputManager->getMouseCoordsInternal();
						auto final_size   = it->second.size;
						auto box          = target->position();
						auto [ox, oy]     = box.pos();
						auto [fs_w, fs_h] = box.size();
						Vector2D final_pos{
						    fs_w > 0
						        ? mouse_coords.x - ((mouse_coords.x - ox) / fs_w) * final_size.x
								: ox,
						    fs_h > 0
						        ? mouse_coords.y - ((mouse_coords.y - oy) / fs_h) * final_size.y
								: oy,
						};
						it->second.mode = eFullscreenMode::FSMODE_NONE;
						if (Fullscreen::controller()->isFullscreen(window)) {
							auto _ = Config::Actions::fullscreenWindow(
							    eFullscreenMode::FSMODE_NONE, false, window
							);
						}
						if (!window->isFloating()) {
							auto _ = Config::Actions::floatWindow(
							    Config::Actions::eTogglableAction::TOGGLE_ACTION_ENABLE, window
							);
						}
						g_layoutManager->setTargetGeom(CBox{final_pos, final_size}, target);
					}
				}
			}
		}

		return original(thisptr);
	}
};
#endif

} // namespace hooks

bool register_hooks(void *handle)
{
	bool success = true;

	success &= hooks::Config_Actions_closeWindow::install(handle);
	success &= hooks::CFullscreenController_setWindowFullscreenModeInternal::install(handle);
#ifdef BETTER_FLOATING_BEHAVIOR
	success &= hooks::IHyprRenderer_renderWorkspaceWindows::install(handle);
	success &= hooks::IHyprRenderer_renderWorkspaceWindowsFullscreen::install(handle);
	success &= hooks::Desktop_CViewHitTester_windowAtInternal::install(handle);
#endif
#ifdef BETTER_DRAG_BEHAVIOR
	success &= hooks::CDragStateController_updateDragWindow::install(handle);
#endif

	return success;
}
