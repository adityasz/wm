module wm.Support.Utils;

import std;
import hyprland.desktop;
import hyprland.globals;
import hyprland.helpers;
import hyprland.managers;
import hyprutils.memory;

import wm.Support.Logging;

namespace wm {

bool (*on_before_focus_window)(const PHLWINDOW &) = nullptr;

void focus_and_raise_window(const PHLWINDOW &window, bool activate_layout)
{
	if (!window) [[unlikely]]
		return;
	log<LogLevel::DEBUG, "focus_and_raise_window: {}">(window.get());
	if (auto last_monitor = Desktop::focusState()->monitor();
	    last_monitor
	    && last_monitor->m_activeSpecialWorkspace
	    && window->m_monitor == last_monitor
	    && !(std::to_underlying(window->m_state.value())
	         & std::to_underlying(Desktop::View::eWindowState::WINDOW_STATE_PINNED))
	    && window->m_workspace != last_monitor->m_activeSpecialWorkspace) {
		last_monitor->setSpecialWorkspace(nullptr);
	}
	if (activate_layout && (!on_before_focus_window || !on_before_focus_window(window))) {
		if (const auto &group = window->grouping().group())
			group->setCurrent(window);
	}
	Desktop::focusState()->fullWindowFocus(
	    window, Desktop::FOCUS_REASON_DISPATCH_FOCUSWINDOW, nullptr, false
	);
	// UGLY: When window->m_workspace is not visible, CFocusState::rawWindowFocus calls
	// changeWorkspace() and returns early assuming changeWorkspace() will focus the window.
	// However, CMonitor::changeWorkspace() skips fullWindowFocus() if the currently focused
	// window is pinned (WINDOW_STATE_PINNED), leaving the pinned window focused on the new
	// workspace. Now that the workspace is visible, call fullWindowFocus() again to actually
	// focus the target window.
	if (Desktop::focusState()->window() != window) {
		Desktop::focusState()->fullWindowFocus(
		    window, Desktop::FOCUS_REASON_DISPATCH_FOCUSWINDOW, nullptr, false
		);
	}
	if (Desktop::focusState()->window() == window)
		Desktop::windowState()->raise(window);
	g_pInputManager->simulateMouseMovement();
	if (auto monitor = window->m_monitor.lock())
		Desktop::focusState()->rawMonitorFocus(monitor);
}

} // namespace wm
