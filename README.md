# WM

A Hyprland plugin that improves window management.

## Installation

> [!WARNING]
> See [GCC bug 99931](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=99931) and
> [CWG2973](https://www.open-std.org/jtc1/sc22/wg21/docs/cwg_active.html#2973)[^1].
> TL;DR: GCC may not be able to compile this, so use Clang.

The `master` branch is compatible with Hyprland v0.57.2.

- Install [cxxmgen](https://github.com/adityasz/cxxmgen). (Modules speed up
  compile times a lot[^2].)
- Generate the build system:
  ```console
  $ cmake --preset release-build -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
  ```
- Compile: `cmake --build build/release -j [<jobs>]`.
- Install: `cmake --install build/release --prefix ~/.local` will install the
  plugin at `~/.local/lib/libwm.so`.
- Load it with `hl.plugin.load(os.getenv("HOME") .. "/.local/lib/libwm.so")`.

### Options

The following options can be set when generating the build system:

- `-DBETTER_FLOATING_BEHAVIOR=<ON|OFF>`: Hyprland hardcodes "floating windows
  always on top". This is strictly worse than having a dedicated property like
  `CWindow::m_alwaysOnTop` (it should be trivial to see why). This plugin hooks
  rendering and mouse input functions to treat `Desktop::windowState()->windows()`
  as z-order. Disable hooks by turning off this option.

- `-DBETTER_DRAG_BEHAVIOR=<ON|OFF>`: Drag a fullscreen/maximized window to make
  it floating. Works when the `wm.fullscreen` [dispatcher](#dispatchers) is used.

- `-DSWITCHER_MOD=<KEY>`: The modifier key to be held for using the app and
  window switchers [default for release build: `KEY_LEFTMETA`]. See
  [`/usr/include/linux/input-event-codes.h`](https://github.com/torvalds/linux/blob/master/include/uapi/linux/input-event-codes.h)
  for the list of keys.

  Use [<kbd>shift</kbd>]<kbd>tab</kbd> for switching between applications, and
  [<kbd>shift</kbd>]<kbd>\`</kbd> for switching between windows of an app. These
  are hardcoded in
  [`lib/WindowManager/WindowManager.cpp`](lib/WindowManager/WindowManager.cpp)`:WindowManager::on_key_press(IKeyboard::SKeyEvent e, Event::SCallbackInfo &info)`.
  It makes sense to keep these values compile-time constants since this function
  is run on each keypress and release.

- `-DHASH_CHECK=<ON|OFF>`: Enable/disable hash check (useful when you apply non-ABI
  breaking patches to Hyprland and don't want to install headers again).

- `-DDEBUG_LOGS=<ON|OFF>`: Enable/disable debug logs.

## Configuration

Defaults:
```lua
hl.config({
    plugin = {
        wm = {
            app_switcher = {
                container = {
                    background_color = "#ffffff10",
                    border_color = "#ffffff55",
                    border_width = 1,
                    rim_mid_alpha = 0.16,
                    rim_end_alpha = 0.48,
                    padding = 32,
                    radius = 76,
                    rounding_power = 4,
                },
                selection = {
                    background_color = "#ffffff1c",
                    rim_start_alpha = 0.85,
                    rim_mid_alpha = 0.14,
                    rim_end_alpha = 0.40,
                    padding = 16,
                    radius = 60,
                },
                icons = {
                    size = 120,
                    separation = 44,
                    theme = "", -- themes must be comma-separated, e.g., "a,b,c"
                }
            }
        }
    }
})
```

### Dispatchers

- `wm.focus_or_exec({ class, command })`: Focus the last used window with
  `CWindow::m_initialClass` `class` or execute `command`.
  For example,
  `hl.bind("SUPER + 1", hl.plugin.wm.focus_or_exec({ class = "kitty", command = "runapp -o kitty" }))`.
- `wm.move_or_exec({ class, command })`: Focus the last used window with
  `CWindow::m_initialClass` `class` after moving it to the current workspace if
  it is not on the current workspace, or execute `command`.
  For example,
  `hl.bind("SUPER + SHIFT + 1", hl.plugin.wm.move_or_exec({ class = "kitty", command = "runapp -o kitty" }))`.
- `wm.fullscreen(mode, toggle?)`: `mode` can be `"maximized"` or `"fullscreen"`,
  and `toggle` is a boolean (`true` by default). `wm.fullscreen("disabled")` can
  be used to set the fullscreen state to `FSMODE_NONE`.
  For example, `hl.bind("SUPER + I", hl.plugin.wm.fullscreen("maximized"))`.

  It makes the window floating and resizes it to the size of a maximized/fullscreen
  window (before changing its fullscreen state). This allows maximizing multiple
  windows on the same workspace without having the last maximized window resize
  to its original size. When restoring a window, the previous size/tiling status
  is restored.

  Note that the tiled status of the window must not change if it was
  fullscreened using this plugin; use something like this from my config:
  ```lua
  if ENABLE_PLUGIN_WM then
      wm_bind("T", function()
          local w = hl.get_active_window()
          if not w then return end
          if w.fullscreen ~= 0 then
              hl.dispatch(hl.plugin.wm.fullscreen("disabled"))
              hl.dispatch(hl.dsp.window.float({ action = "disable" }))
              return
          end
          hl.dispatch(hl.dsp.window.float({ action = "toggle" }))
      end)
  else
      wm_bind("T", hl.dsp.window.float({ action = "toggle" }))
  end
  ```
  where `wm_bind` just prepends `SUPER +` to the keys and calls `hl.bind()`.
  (There is no practical reason to have a distinction between "floating and
  fullscreen" and "tiled and fullscreen" other than to work around limitations
  in the built-in layouts[^3].)

[Example binds](https://github.com/adityasz/dotfiles/blob/master/.config/hypr/keymap.lua).

[^1]: A Hyprland header unit
[contains](https://github.com/hyprwm/Hyprland/blob/5ba33f846129f3e6c0505b19f94634b24505e828/src/plugins/PluginAPI.hpp#L36)
`using identifier = struct<unnamed>;` in the global namespace. From
[`dcl.typedef#2`](https://eel.is/c++draft/dcl.typedef#2) and
[`basic.link#4.11`](https://eel.is/c++draft/basic.link#4.11), my understanding
is that `identifier` has external linkage. Thus, cxxmgen emits a
`using ::identifier;` in the export block of the generated module. Clang and
other compilers assign the same linkage, but gcc says that `identifier` has no
linkage. The proposed change to the draft explicitly specifies the linkage. gcc
16.1.1 is affected; I have not checked others.

[^2]: Incremental builds (modifying just a few `.cpp` files) can be several
times faster. Clean builds are also significantly faster (even including the
time it takes to generate and build wrapper modules).

[^3]: When a window is untiled and tiled, due to a limitation in Hyprland's
built-in layouts, it may not go back to its previous spot. Also, Hyprland's
built-in layouts are rudimentary: There is no way to tile a window in a certain
direction, which is what is needed most of the time. Usually, one spends enough
time on a fullscreen window to not care about where it was tiled before it was
fullscreened. Instead, one wants it to appear next to a certain other window. I
will add a layout to this plugin with a better tree at some point in the future.
