module;

#include <cassert>

module wm.Support.Utils;

import std;
import hyprland.desktop;
import hyprland.globals;
import hyprland.helpers;
import hyprland.managers;
import hyprutils.memory;

import wm.Support.Logging;

namespace wm {

void focus_and_raise_window(
    const PHLWINDOW &window, const CSharedPointer<CWLSurfaceResource> &pSurface
)
{
	log<LogLevel::DEBUG, "focus_and_raise_window: {}">(window.get());
	if (auto last_monitor = Desktop::focusState()->monitor();
	    last_monitor
	    && last_monitor->m_activeSpecialWorkspace
	    && window->m_workspace != last_monitor->m_activeSpecialWorkspace) {
		last_monitor->setSpecialWorkspace(nullptr);
	}
	if (const auto &group = window->grouping().group())
		group->setCurrent(window);
	Desktop::focusState()->fullWindowFocus(
	    window, Desktop::FOCUS_REASON_DISPATCH_FOCUSWINDOW, pSurface, false
	);
	// UGLY: When window->m_workspace is not visible, CFocusState::rawWindowFocus calls
	// changeWorkspace() and returns early assuming changeWorkspace() will focus the window.
	// However, CMonitor::changeWorkspace() skips fullWindowFocus() if the currently focused
	// window is pinned (WINDOW_STATE_PINNED), leaving the pinned window focused on the new
	// workspace. Now that the workspace is visible, call fullWindowFocus() again to actually
	// focus the target window.
	if (Desktop::focusState()->window() != window) {
		Desktop::focusState()->fullWindowFocus(
		    window, Desktop::FOCUS_REASON_DISPATCH_FOCUSWINDOW, pSurface, false
		);
	}
	Desktop::windowState()->raise(window);
	g_pInputManager->simulateMouseMovement();
	if (auto monitor = window->m_monitor.lock())
		Desktop::focusState()->rawMonitorFocus(monitor);
}

} // namespace wm
