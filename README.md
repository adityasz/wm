> [!NOTE]
>
> This branch contains AI generated layout code. The prompts were good and the
> code is stable, but it is not reviewed by a human. Hyprland upstream slop is
> worse than AI slop (at least when I prompt AI it writes far better code after
> a few turns than Hyprland). Since Hyprland is very unstable, I am better off
> delegating layout stuff to an AI which can run thousands of operations in a
> few seconds (bottlenecked only by Hyprland slop being very inefficient) and
> patch bugs every time a new Hyprland release is out.
>
> There are many bugs in Hyprland groups which were exposed by my fuzzer; groups
> should not exist in the first place.

# wm

A Hyprland plugin for optimal window management.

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
- Compile: `cmake --build build/release [-j [jobs]]`.
- Install: `cmake --install build/release --prefix ~/.local` will install the
  plugin at `~/.local/lib/libwm.so`.
- Load it with `hl.plugin.load(os.getenv("HOME") .. "/.local/lib/libwm.so")`.

### Options

The following options can be set when generating the build system:

- `-DBETTER_FLOATING_BEHAVIOR=<ON|OFF>`: Hook rendering and pointer hit testing
  functions to allow floating windows to go behind tiled windows (default:
  `ON`), as well as allow windows to render above fullscreen windows when
  raised.

- `-DBETTER_DRAG_BEHAVIOR=<ON|OFF>`: Drag a fullscreen window to make it
  floating (default: `ON`). Works when the `wm.fullscreen`
  [dispatcher](#dispatchers) is used.

- `-DSWITCHER_MOD=<KEY>`: The modifier key to be held for using the app and
  window switchers (default for release build: `KEY_LEFTMETA`). See
  [`/usr/include/linux/input-event-codes.h`](https://github.com/torvalds/linux/blob/master/include/uapi/linux/input-event-codes.h)
  for the list of keys. Use [<kbd>shift</kbd>]<kbd>tab</kbd> for switching
  between applications, and [<kbd>shift</kbd>]<kbd>\`</kbd> for switching
  between windows of an app.

- `-DHASH_CHECK=<ON|OFF>`: Check compositor hash (default: `ON`). Set to `OFF`
  when you apply non-ABI breaking patches to Hyprland and don't want to install
  headers again.

- `-DDEBUG_LOGS=<ON|OFF>`: Debug logs (default: `OFF`).

## Configuration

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

## Dispatchers

- `wm.focus_or_exec(app_id, command)`: Focus the last used window with
  initial app ID `app_id` after switching to its workspace if required, or
  execute `command` if there is no window with that app ID. Example:
  ```lua
  hl.bind("SUPER + 1", hl.plugin.wm.focus_or_exec("kitty", "runapp -o kitty"))
  ```

- `wm.move_or_exec(app_id, command)`: Focus the last used window with initial
  app ID `app_id` after moving it to the current workspace if it is not on the
  current workspace, or execute `command` if there is no window what that app
  ID. Example:
  ```lua
  hl.bind("SUPER + 1", hl.plugin.wm.move_or_exec("kitty", "runapp -o kitty"))
  ```

- `wm.fullscreen(mode, toggle?)`: Fullscreen a window. `mode` can be
  `"maximized"` or `"fullscreen"`, and `toggle` is a boolean (`true` by
  default). `wm.fullscreen("disabled")` can be used to set the fullscreen state
  to `FSMODE_NONE`. Example:
  ```lua
  hl.bind("SUPER + I", hl.plugin.wm.fullscreen("maximized"))`.
  ```

  It makes the window floating and resizes it to the size of a
  maximized/fullscreen window (before changing its fullscreen state). This
  allows maximizing multiple windows on the same workspace without having the
  last maximized window resize to its original size. When restoring a window,
  the previous size/tiling status is restored.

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

[Example binds](https://github.com/adityasz/dotfiles/blob/master/.config/hypr/keymap.lua).

## Tree

This plugin provides an i3-like tree[^3] that has two types of nodes: containers
and tiles. A container can contain other containers or tiles. A tile contains
windows, with one window visible at a time. Containers can be horizontal or
vertical, which specifies how other containers or tiles within them are laid
out. Tiles can be swapped, and windows can be moved into and out of tiles to
create new tiles or containers in any direction. In the future, I might add
support for focusing the parent of the current node to conduct larger scale
operations on the tree.

## A better way of doing window management

Tiling window managers render floating windows above tiled windows. This is
strictly less expressive than having a dedicated property to keep certain
windows always on top (which can be set to true for all floating windows to get
their existing behavior). They also do not allow certain windows to be raised
above a fullscreen window. The reason tiling window managers make these
decisions is that they do not provide actions to focus arbitrary windows. They
only provide actions to shift focus directionally or switch workspaces
(switching focus to some window on that workspace). This means that focusing
windows requires O(|windows| + |workspaces|) key presses. The usual workaround
is to reserve a workspace for each commonly used window, e.g., reserve workspace
1 for the terminal, and then bind super + 1 to switch to workspace 1. This is
terrible since it fails when a layout having the terminal next to an arbitrary
window is required, in which case the terminal window (or the other window) will
be moved to an arbitrary workspace. This will result in O(|workspaces|)
keypresses to scan through the workspaces to find the window later.

This plugin enables a class of layouts that are a strict superset[^4] of all
existing methods that I am aware of. Actions are more efficient, "memoryless",
and take fewer keypresses than (or in the worst case the same number of
keypresses as) existing window managers.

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

[^3]: The default tree in Hyprland is a binary tree. Since multiple binary trees
can represent the same layout, to change the layout, one has to (1) remember the
sequence of operations used to achieve the current layout in order to (2)
visualize the tree for the current layout. Then, one has to (3) visualize the
tree for the target layout and (4) identify the operations required to get to
the target layout, which is usually a combination of swaps, toggle-split, and
a lot of resize operations. Binary trees only work for the kinds of layouts
typically seen in hyprland screenshots; they are worse than not having a tree
for most real work.

[^4]: Assuming always-on-top-like functionality is implemented. Since (1) I do
not need an unpinned window always on top on a workspace, and (2) upstream
Hyprland is slop and brittle, I have not implemented it.
