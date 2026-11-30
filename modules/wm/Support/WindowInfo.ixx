export module wm.Support.WindowInfo;

import absl;
import hyprland.desktop;
import hyprland.managers;
import hyprutils.math;

using Desktop::View::CWindow;
using Fullscreen::eFullscreenMode;
using Hyprutils::Math::Vector2D;

export namespace wm {

/// Saved pre-fullscreen geometry and state for a window fullscreened via `wm.fullscreen`.
struct WindowInfo {
	/// Window position before entering fullscreen/maximized mode.
	Vector2D        position;
	/// Window size (or last floating size if tiled) before entering fullscreen/maximized mode.
	Vector2D        size;
	/// Whether the window was floating before entering fullscreen/maximized mode.
	bool            floating;
	/// Active or displaced fullscreen mode (`FSMODE_MAXIMIZED` or `FSMODE_FULLSCREEN`).
	eFullscreenMode mode;
};

using WindowInfoMap = absl::flat_hash_map<const CWindow *, WindowInfo>;

} // namespace wm
