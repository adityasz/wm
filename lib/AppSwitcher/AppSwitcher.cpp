module;

#include <GLES3/gl32.h>
#include <cassert>
#include <wayland-server-core.h>

module wm.AppSwitcher;

import std;
import hyprland.globals;
import hyprland.render;

import wm.AppInfoLoader;
import wm.Support.ComptimeString;
import wm.Support.Logging;
import wm.Support.Utils;

using namespace wm;
using namespace std::chrono_literals;

using std::size_t, std::uint64_t;
using Hyprutils::Memory::makeUnique;

AppSwitcherConfig::AppSwitcherConfig(void *handle) :
    container_background_color(
        add_config<CColorValue, "app_switcher:container:background_color">(handle, 0x10'ff'ff'ff)
    ),
    container_border_color(
        add_config<CColorValue, "app_switcher:container:border_color">(handle, 0x55'ff'ff'ff)
    ),
    container_border_width(
        add_config<CFloatValue, "app_switcher:container:border_width">(handle, 1)
    ),
    container_rim_mid_alpha(
        add_config<CFloatValue, "app_switcher:container:rim_mid_alpha">(handle, 0.16F)
    ),
    container_rim_end_alpha(
        add_config<CFloatValue, "app_switcher:container:rim_end_alpha">(handle, 0.48F)
    ),
    container_padding(add_config<CFloatValue, "app_switcher:container:padding">(handle, 32)),
    container_radius(add_config<CIntValue, "app_switcher:container:radius">(handle, 76)),
    container_rounding_power(
        add_config<CFloatValue, "app_switcher:container:rounding_power">(handle, 4.F)
    ),
    selection_background_color(
        add_config<CColorValue, "app_switcher:selection:background_color">(handle, 0x1c'ff'ff'ff)
    ),
    selection_rim_start_alpha(
        add_config<CFloatValue, "app_switcher:selection:rim_start_alpha">(handle, 0.85F)
    ),
    selection_rim_mid_alpha(
        add_config<CFloatValue, "app_switcher:selection:rim_mid_alpha">(handle, 0.14F)
    ),
    selection_rim_end_alpha(
        add_config<CFloatValue, "app_switcher:selection:rim_end_alpha">(handle, 0.40F)
    ),
    selection_padding(add_config<CFloatValue, "app_switcher:selection:padding">(handle, 16)),
    selection_radius(add_config<CIntValue, "app_switcher:selection:radius">(handle, 60)),
    icon_size(add_config<CFloatValue, "app_switcher:icons:size">(handle, 120)),
    icon_sep(add_config<CFloatValue, "app_switcher:icons:separation">(handle, 44)),
    icon_theme(add_config<CStringValue, "app_switcher:icons:theme">(handle, ""))
{}

AppSwitcher::AppSwitcher(const AppSwitcherConfig &config) :
    app_info_loader(
        AppInfoLoaderConfig{
            .icon_size = config.icon_size->value(), .icon_theme = config.icon_theme->value()
        }
    ),
    app_id_focus_history(nullptr),
    app_stuff_map(nullptr),
    timer(nullptr),
    active(false),
    visible(false),
    dirty(false),
    idx(0),
    max_entries(20),
    config(config)
{
	icon_texture_cache.reserve(max_entries);
	load_config();
}

void AppSwitcher::load_config()
{
	container_color =
	    CHyprColor{static_cast<uint64_t>(config.container_background_color->value())};
	const auto border_color =
	    CHyprColor{static_cast<uint64_t>(config.container_border_color->value())};

	// Directional top-left specular glass rim
	constexpr float glass_rim_angle = std::numbers::pi_v<float> / 4.F;
	auto            scale_alpha     = [](const CHyprColor &c, double factor) {
		auto out = c;
		out.a    = std::clamp(c.a * factor, 0.0, 1.0);
		return out;
	};
	container_border_gradient = Config::CGradientValueData{
	    {
	        border_color,
	        scale_alpha(border_color, config.container_rim_mid_alpha->value()),
	        scale_alpha(border_color, config.container_rim_end_alpha->value()),
	    },
	    glass_rim_angle,
	};
	selection_border_gradient = Config::CGradientValueData{
	    {
	        scale_alpha(border_color, config.selection_rim_start_alpha->value()),
	        scale_alpha(border_color, config.selection_rim_mid_alpha->value()),
	        scale_alpha(border_color, config.selection_rim_end_alpha->value()),
	    },
	    glass_rim_angle,
	};

	static auto shadow_enabled = CConfigValue<Config::INTEGER>("decoration:shadow:enabled");
	static auto shadow_sharp   = CConfigValue<Config::INTEGER>("decoration:shadow:sharp");
	static auto shadow_range   = CConfigValue<Config::INTEGER>("decoration:shadow:range");
	static auto shadow_scale   = CConfigValue<Config::FLOAT>("decoration:shadow:scale");
	static auto shadow_offset  = CConfigValue<Config::VEC2>("decoration:shadow:offset");
	static auto shadow_color =
	    CConfigValue<Config::IComplexConfigValue>("decoration:shadow:color");
	auto        offset          = *shadow_offset;
	const auto *shadow_gradient = static_cast<Config::CGradientValueData *>(shadow_color.ptr());
	auto        has_alpha =
	    std::ranges::any_of(shadow_gradient->m_colors, [](const auto &c) { return c.a > 0.0; });
	shadow = {
	    .enabled = static_cast<bool>(*shadow_enabled)
	               && *shadow_range > 0
	               && *shadow_scale > 0.F
	               && has_alpha,
	    .sharp   = static_cast<bool>(*shadow_sharp),
	    .range   = static_cast<int>(*shadow_range),
	    .scale   = static_cast<float>(*shadow_scale),
	    .offset  = {offset.x, offset.y},
	    .color   = *shadow_gradient,
	};

	container_padding        = config.container_padding->value();
	container_radius         = config.container_radius->value();
	container_rounding_power = std::clamp(config.container_rounding_power->value(), 1.F, 10.F);
	container_border_width   = config.container_border_width->value();

	selection_color =
	    CHyprColor{static_cast<uint64_t>(config.selection_background_color->value())};
	selection_padding = config.selection_padding->value();
	selection_radius  = static_cast<int>(config.selection_radius->value());

	icon_size = config.icon_size->value();
	icon_sep  = config.icon_sep->value();
}

void AppSwitcher::reset_config()
{
	load_config();
	app_info_loader.reset_config(
	    {.icon_size = icon_size, .icon_theme = config.icon_theme->value()}
	);
}

void AppSwitcher::activate(
    std::vector<const char *>                   *app_id_focus_history,
    absl::flat_hash_map<const char *, AppStuff> *app_stuff_map
)
{
	if (app_id_focus_history->empty()) [[unlikely]] {
		log<LogLevel::DEBUG, "AppSwitcher: no apps to switch, refusing to activate">();
		return;
	}

	if (auto focused_window = Desktop::focusState()->window();
	    focused_window && focused_window->m_monitor) [[likely]]
		target_monitor = focused_window->m_monitor;
	else
		target_monitor = Desktop::focusState()->monitor();
	if (!target_monitor) [[unlikely]]
		return;

	first_tab_press = std::chrono::system_clock::now();

	active = true;

	if (!dirty) [[likely]] {
		timer = wl_event_loop_add_timer(
		    g_pCompositor->m_wlEventLoop,
		    [](void *data) {
			    auto *self    = static_cast<AppSwitcher *>(data);
			    self->visible = true;
			    self->damage_switcher();
			    return 0;
		    },
		    this
		);
		wl_event_source_timer_update(timer, 100);
	}

	log<LogLevel::TRACE, "show: {}">(*app_id_focus_history);
	this->idx                  = 0;
	this->app_id_focus_history = app_id_focus_history;
	this->app_stuff_map        = app_stuff_map;

	if (!dirty) [[likely]]
		load_icon_textures();
}

bool AppSwitcher::is_active() const { return active; }

void AppSwitcher::highlight_next(bool backwards)
{
	if (!backwards) {
		idx++;
		if (idx == static_cast<int>(app_id_focus_history->size()))
			idx = 0;
	} else {
		if (idx)
			idx--;
		else
			idx = static_cast<int>(app_id_focus_history->size()) - 1;
	}

	assert(
	    (idx >= 0 && idx < static_cast<int>(app_id_focus_history->size())) && "idx out of bounds"
	);

	damage_switcher();
}

void AppSwitcher::focus_selected()
{
	assert(
	    (idx >= 0 && idx < static_cast<int>(app_id_focus_history->size())) && "idx out of bounds"
	);

	auto target_window = app_stuff_map->at((*app_id_focus_history)[idx]).windows.front().lock();
	deactivate();
	focus_and_raise_window(target_window);
}

void AppSwitcher::deactivate()
{
	if (visible)
		damage_switcher();

	if (timer) [[likely]] {
		wl_event_source_remove(timer);
		timer = nullptr;
	}
	active  = false;
	visible = false;
	target_monitor.reset();
}

void AppSwitcher::on_close_app(const char *closing_app_id)
{
	// no app will be left after this is closed, so deactivate
	if (app_id_focus_history->size() == 1)
		return deactivate();

	for (const auto &[i, app_id] : *app_id_focus_history | std::views::enumerate) {
		if (app_id == closing_app_id) {
			if (visible)
				damage_switcher();
			if (idx == i && static_cast<size_t>(idx) == app_id_focus_history->size() - 1)
				idx = 0;
			else if (idx > i)
				idx--;
			return;
		}
	}
}

void AppSwitcher::damage_switcher() const
{
	auto *monitor = target_monitor.get();
	if (!monitor) [[unlikely]]
		return;
	auto container_box = get_container_box(*monitor);
	monitor->addDamage(container_box.copy().round());
	if (shadow.enabled)
		monitor->addDamage(get_shadow_box(container_box, shadow, monitor->m_scale).round());
}

CBox AppSwitcher::get_container_box(const Monitor::CMonitor &monitor) const
{
	auto num_icons    = app_id_focus_history->size();
	auto total_width  = container_padding * 2 + icon_size * num_icons + icon_sep * (num_icons - 1);
	auto total_height = 2 * container_padding + icon_size;
	auto center       = monitor.m_size * monitor.m_scale / 2;
	return CBox(
	    center.x - total_width / 2.0, center.y - total_height / 2.0, total_width, total_height
	);
}

CBox AppSwitcher::get_shadow_box(
    const CBox &container_box, const ShadowConfig &shadow, double monitor_scale
) const
{
	auto box = container_box.copy();
	box.expand(shadow.range * monitor_scale);
	box.scaleFromCenter(std::clamp(shadow.scale, 0.F, 1.F));
	box.translate(shadow.offset * monitor_scale);
	return box;
}

std::vector<CUniquePointer<IPassElement>> AppSwitcher::render(Render::CRenderContext &ctx)
{
	if (dirty) [[unlikely]]
		return {};

	auto *monitor = ctx.m_data.pMonitor.get();

	if (!visible) {
		if (std::chrono::system_clock::now() - first_tab_press < 100ms)
			return {};
		visible = true;
	}

	// TODO: cache for each monitor and recalc when monitor changes
	auto container_box = get_container_box(*monitor);

	std::vector<CUniquePointer<IPassElement>> elements;
	elements.reserve(app_id_focus_history->size() + 5);
	auto append_rect = [&elements,
	                    this](const CHyprColor &color, const CBox &box, int round, bool blur) {
		CRectPassElement::SRectData data;
		data.box           = box;
		data.color         = color;
		data.round         = round;
		data.roundingPower = container_rounding_power;
		data.blur          = blur && color.a < 1.0;
		elements.emplace_back(makeUnique<CRectPassElement>(std::move(data)));
	};
	auto append_border = [&elements, this, scale = monitor->m_scale](
	                         const CBox                       &box,
	                         const Config::CGradientValueData &gradient,
	                         int                               radius,
	                         double                            logical_width
	                     ) {
		auto logical_border = std::max(1, static_cast<int>(std::round(logical_width)));
		auto scaled_border  = std::max(1, static_cast<int>(std::round(logical_border * scale)));
		CBorderPassElement::SBorderData data;
		data.box           = box.copy().expand(-scaled_border);
		data.grad1         = gradient;
		data.round         = std::max(0, radius - scaled_border);
		data.outerRound    = radius;
		data.roundingPower = container_rounding_power;
		data.borderSize    = logical_border;
		elements.emplace_back(makeUnique<CBorderPassElement>(std::move(data)));
	};

	if (shadow.enabled) {
		// TODO: cache for each monitor and recalc when monitor changes
		auto shadow_box   = get_shadow_box(container_box, shadow, monitor->m_scale);
		auto shadow_range = static_cast<int>(std::round(shadow.range * monitor->m_scale));

		if (shadow.sharp) {
			CBorderPassElement::SBorderData data;
			data.box           = shadow_box.copy().expand(-shadow_range);
			data.grad1         = shadow.color;
			data.round         = container_radius;
			data.outerRound    = container_radius;
			data.roundingPower = container_rounding_power;
			data.borderSize    = shadow.range;
			elements.emplace_back(makeUnique<CBorderPassElement>(std::move(data)));
		} else {
			g_pHyprRenderer->drawShadow(
			    ctx,
			    shadow_box,
			    container_radius,
			    container_rounding_power,
			    shadow_range,
			    shadow.color,
			    1.F,
			    Render::SWindowRenderPresentation{}
			);
		}
	}

	append_rect(container_color, container_box, container_radius, true);

	if (container_border_width > 0) {
		append_border(
		    container_box, container_border_gradient, container_radius, container_border_width
		);
	}

	// TODO: use multiple rows when too many icons
	double icon_x   = container_box.x + container_padding;
	double icon_y   = container_box.y + container_padding;
	CBox   icon_box = {icon_x, icon_y, icon_size, icon_size};
	for (const auto &[i, app_id] : *app_id_focus_history | std::views::enumerate) {
		if (i == idx && selection_color.a > 0.0) {
			CBox selection_box = {
			    icon_x - selection_padding,
			    icon_y - selection_padding,
			    icon_size + 2 * selection_padding,
			    icon_size + 2 * selection_padding
			};

			append_rect(selection_color, selection_box, selection_radius, false);

			if (container_border_width > 0)
				append_border(selection_box, selection_border_gradient, selection_radius, 1.0);
		}

		auto &[_, app_stuff] = *app_stuff_map->find(app_id); // must exist
		auto app_name        = app_stuff.app_name;
		auto texture_ptr = std::get_if<CSharedPointer<Render::ITexture>>(&app_stuff.icon_texture);
		if (!texture_ptr) [[unlikely]] {
			log<LogLevel::TRACE, "AppSwitcher: data not available for class={}">(app_id);
			icon_x     += icon_size + icon_sep;
			icon_box.x += icon_size + icon_sep;
			continue;
		}
		auto icon_texture = *texture_ptr;

		if (icon_texture && icon_texture->m_texID) [[likely]] {
			CTexPassElement::SRenderData data;
			data.tex = icon_texture;
			data.box = icon_box;
			elements.emplace_back(makeUnique<CTexPassElement>(std::move(data)));
		} else {
			log<LogLevel::DEBUG, "AppSwitcher: icon not available for {}">(app_name);
		}

		icon_box.x += icon_size + icon_sep;
		icon_x     += icon_size + icon_sep;
	}

	return elements;
}

void AppSwitcher::load_icon_textures()
{
	for (auto &[app_id, app_stuff] : *app_stuff_map) {
		if (std::holds_alternative<CSharedPointer<Render::ITexture>>(app_stuff.icon_texture)
		    || std::holds_alternative<std::monostate>(app_stuff.icon_texture)) {
			continue;
		}

		auto it = icon_texture_cache.find(app_id);
		if (it == icon_texture_cache.end()) [[unlikely]]
			continue;

		auto *future = std::get_if<std::future<Image>>(&it->second);
		if (!future)
			continue;

		if (future->wait_for(0s) != std::future_status::ready) [[unlikely]]
			continue;

		auto icon = future->get();
		if (!icon.buffer) [[unlikely]] {
			it->second             = std::monostate{};
			app_stuff.icon_texture = std::monostate{};
			continue;
		}

		auto texture    = g_pHyprRenderer->createTexture();
		texture->m_size = {static_cast<double>(icon.width), static_cast<double>(icon.height)};

		glGenTextures(1, &texture->m_texID);
		glBindTexture(GL_TEXTURE_2D, texture->m_texID);

		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		auto format = icon.format != ImageFormat::RGB ? GL_RGBA : GL_RGB;
		switch (icon.format) {
		case ImageFormat::RGB:  format = GL_RGB; break;
		case ImageFormat::BGRA: [[fallthrough]]; // swizzling done later
		case ImageFormat::RGBA: format = GL_RGBA; break;
		}
		glTexImage2D(
		    GL_TEXTURE_2D,
		    0,
		    format,
		    icon.width,
		    icon.height,
		    0,
		    format,
		    GL_UNSIGNED_BYTE,
		    icon.buffer.get()
		);
		if (icon.format == ImageFormat::BGRA) {
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
		}
		glBindTexture(GL_TEXTURE_2D, 0);

		it->second             = texture;
		app_stuff.icon_texture = texture;
	}
}

std::variant<std::monostate, IconPending, CSharedPointer<Render::ITexture>>
AppSwitcher::load_app_icon(const char *app_id)
{
	auto [it, inserted] = icon_texture_cache.try_emplace(app_id, std::monostate{});
	if (inserted) {
		if (auto icon = app_info_loader.get_app_icon(app_id)) [[likely]] {
			it->second = std::move(*icon);
			return IconPending{};
		}
		return {};
	}
	return std::visit(
	    [](auto &value)
	        -> std::variant<std::monostate, IconPending, CSharedPointer<Render::ITexture>> {
		    using T = std::decay_t<decltype(value)>;
		    if constexpr (std::is_same_v<T, std::monostate>)
			    return {};
		    else if constexpr (std::is_same_v<T, std::future<Image>>)
			    return IconPending{};
		    else if constexpr (std::is_same_v<T, CSharedPointer<Render::ITexture>>)
			    return value;
	    },
	    it->second
	);
}

void AppSwitcher::prune_cache(std::span<const char *> app_ids_to_keep)
{
	max_entries = std::max(20uz, app_ids_to_keep.size() + app_ids_to_keep.size() / 4);
	if (icon_texture_cache.size() <= max_entries) [[likely]]
		return;

	size_t size_before_pruning = icon_texture_cache.size();
	for (auto it = icon_texture_cache.begin(); it != icon_texture_cache.end();) {
		if (icon_texture_cache.size() == std::max(20uz, app_ids_to_keep.size()))
			break;
		if (!std::ranges::contains(app_ids_to_keep, it->first))
			icon_texture_cache.erase(it++);
		else
			++it;
	}

	if (icon_texture_cache.size() * 2 < size_before_pruning
	    && icon_texture_cache.size() <= max_entries) {
		icon_texture_cache = decltype(icon_texture_cache)(
		    std::make_move_iterator(icon_texture_cache.begin()),
		    std::make_move_iterator(icon_texture_cache.end())
		);
	}
}

llvm::SmallVector<PHLWINDOWREF, 8> AppSwitcher::selected_windows() const
{ return llvm::to_vector<8>(app_stuff_map->find((*app_id_focus_history)[idx])->second.windows); }
