module;

#include <wayland-server-core.h>

export module wm.AppSwitcher;

import std;
import llvm.Support;
import hyprland.config;
import hyprland.desktop;
import hyprland.helpers;
import hyprland.output;
import hyprland.render;
import hyprutils.math;
import hyprutils.memory;
import absl;

import wm.AppInfoLoader;

using Config::Values::CColorValue;
using Config::Values::CStringValue;
using Config::Values::CIntValue;
using Config::Values::CFloatValue;
using Hyprutils::Math::CBox;
using Hyprutils::Math::CRegion;
using Hyprutils::Math::Vector2D;
using Hyprutils::Memory::CSharedPointer;
using Hyprutils::Memory::CUniquePointer;

export namespace wm {

struct IconPending {};

struct ShadowConfig {
	bool                       enabled;
	bool                       sharp;
	int                        range;
	float                      scale;
	Vector2D                   offset;
	Config::CGradientValueData color;
};

struct AppStuff {
	llvm::SmallVector<PHLWINDOWREF>                                             windows;
	std::string_view                                                            app_name;
	// shared pointer is used because Hyprland "needs" it
	std::variant<std::monostate, IconPending, CSharedPointer<Render::ITexture>> icon_texture;
};

struct AppSwitcherConfig {
	CSharedPointer<CColorValue>  container_background_color;
	CSharedPointer<CColorValue>  container_border_color;
	CSharedPointer<CFloatValue>  container_border_width;
	CSharedPointer<CFloatValue>  container_rim_mid_alpha;
	CSharedPointer<CFloatValue>  container_rim_end_alpha;
	CSharedPointer<CFloatValue>  container_padding;
	CSharedPointer<CIntValue>    container_radius;
	CSharedPointer<CFloatValue>  container_rounding_power;
	CSharedPointer<CColorValue>  selection_background_color;
	CSharedPointer<CFloatValue>  selection_rim_start_alpha;
	CSharedPointer<CFloatValue>  selection_rim_mid_alpha;
	CSharedPointer<CFloatValue>  selection_rim_end_alpha;
	CSharedPointer<CFloatValue>  selection_padding;
	CSharedPointer<CIntValue>    selection_radius;
	CSharedPointer<CFloatValue>  icon_size;
	CSharedPointer<CFloatValue>  icon_sep;
	CSharedPointer<CStringValue> icon_theme;

	AppSwitcherConfig(void *handle);
};

class AppSwitcher {
public: // TODO: clean (zero-overhead) abstractions without duplicating methods
	AppInfoLoader app_info_loader;

private:
	// shared pointer is used because Hyprland "needs" it
	absl::flat_hash_map<
	    const char *,
	    std::variant<std::monostate, std::future<Image>, CSharedPointer<Render::ITexture>>>
	                                                   icon_texture_cache;
	std::vector<const char *>                         *app_id_focus_history;
	absl::flat_hash_map<const char *, AppStuff>       *app_stuff_map;
	std::chrono::time_point<std::chrono::system_clock> first_tab_press;
	wl_event_source                                   *timer;
	bool                                               active;
	bool                                               visible;

public:
	PHLMONITORREF target_monitor;
	bool          dirty;

private:
	int      idx;
	uint32_t max_entries;

	int                        container_radius;
	float                      container_rounding_power;
	int                        selection_radius;
	CHyprColor                 container_color;
	CHyprColor                 selection_color;
	double                     container_border_width;
	double                     container_padding;
	double                     selection_padding;
	double                     icon_size;
	double                     icon_sep;
	ShadowConfig               shadow;
	Config::CGradientValueData container_border_gradient;
	Config::CGradientValueData selection_border_gradient;

	AppSwitcherConfig config;

public:
	explicit AppSwitcher(const AppSwitcherConfig &config);

	void reset_config();

	void activate(
	    std::vector<const char *>                   *app_id_focus_history,
	    absl::flat_hash_map<const char *, AppStuff> *app_stuff_map
	);
	[[nodiscard]] bool is_active() const;
	void               highlight_next(bool backwards);
	void               focus_selected();
	void               deactivate();
	void               on_close_app(const char *closing_app_id);
	std::variant<std::monostate, IconPending, CSharedPointer<Render::ITexture>>
	                                   load_app_icon(const char *app_id);
	void                               prune_cache(std::span<const char *> app_ids_to_keep);
	// Need to return a copy since windows might get removed during iteration in
	// the Actions::closeWindow hook
	llvm::SmallVector<PHLWINDOWREF, 8> selected_windows() const;

private:
	void load_config();
	void load_icon_textures();
	void damage_switcher() const;
	[[nodiscard]] CBox
	get_shadow_box(const CBox &, const ShadowConfig &, double monitor_scale) const;
	[[nodiscard]] CBox get_container_box(const Monitor::CMonitor &monitor) const;
	[[gnu::hot]] std::vector<CUniquePointer<IPassElement>> render(Render::CRenderContext &ctx);

	friend class AppSwitcherPassElement;
};

class AppSwitcherPassElement final : public IPassElement {
public:
	explicit AppSwitcherPassElement(AppSwitcher *instance);
	~AppSwitcherPassElement() override = default;

	[[gnu::hot]] std::vector<CUniquePointer<IPassElement>>
	                    draw(Render::CRenderContext &ctx) override;
	bool                needsLiveBlur(Render::CRenderContext &ctx) override;
	bool                needsPrecomputeBlur(Render::CRenderContext &ctx) override;
	std::optional<CBox> boundingBox(Render::CRenderContext &ctx) override;
	CRegion             opaqueRegion(Render::CRenderContext &ctx) override;

	static constexpr const char *pass_name = "AppSwitcherPassElement";

	const char      *passName() override { return pass_name; }
	ePassElementType type() override { return EK_CUSTOM; }

private:
	AppSwitcher *instance;
};

} // namespace wm
