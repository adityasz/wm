module wm.AppSwitcher;

import std;
import hyprland.render;

using namespace wm;

AppSwitcherPassElement::AppSwitcherPassElement(AppSwitcher *instance) : instance(instance) {}

std::vector<CUniquePointer<IPassElement>> AppSwitcherPassElement::draw(Render::CRenderContext &ctx)
{ return instance->render(ctx); }

bool AppSwitcherPassElement::needsLiveBlur(Render::CRenderContext &)
{ return !instance->dirty && instance->container_surface.opacity < 1.F; }

bool AppSwitcherPassElement::needsPrecomputeBlur(Render::CRenderContext &) { return false; }

std::optional<CBox> AppSwitcherPassElement::boundingBox(Render::CRenderContext &ctx)
{
	auto box = instance->get_container_box();
	if (!box.has_value())
		return std::nullopt;

	const auto &shadow = instance->shadow;
	if (shadow.enabled) {
		*box = instance->get_shadow_box(*box, shadow, ctx.m_data.pMonitor->m_scale);
	} else {
		box->expand(instance->container_border_width * ctx.m_data.pMonitor->m_scale);
	}

	return box->scale(1.F / ctx.m_data.pMonitor->m_scale).round();
}

CRegion AppSwitcherPassElement::opaqueRegion(Render::CRenderContext &) { return {}; }
