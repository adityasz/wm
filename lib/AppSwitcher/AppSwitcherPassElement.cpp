module wm.AppSwitcher;

import std;
import hyprland.render;

using namespace wm;

AppSwitcherPassElement::AppSwitcherPassElement(AppSwitcher *instance) : instance(instance) {}

std::vector<CUniquePointer<IPassElement>> AppSwitcherPassElement::draw(Render::CRenderContext &ctx)
{ return instance->render(ctx); }

bool AppSwitcherPassElement::needsLiveBlur(Render::CRenderContext &)
{ return instance->visible && !instance->dirty && instance->container_color.a < 1.0; }

bool AppSwitcherPassElement::needsPrecomputeBlur(Render::CRenderContext &) { return false; }

std::optional<CBox> AppSwitcherPassElement::boundingBox(Render::CRenderContext &ctx)
{
	if (!ctx.m_data.pMonitor) [[unlikely]]
		return std::nullopt;

	auto        box    = instance->get_container_box(*ctx.m_data.pMonitor);
	const auto &shadow = instance->shadow;
	if (shadow.enabled)
		box = instance->get_shadow_box(box, shadow, ctx.m_data.pMonitor->m_scale);

	return box.scale(1.F / ctx.m_data.pMonitor->m_scale).round();
}

CRegion AppSwitcherPassElement::opaqueRegion(Render::CRenderContext &) { return {}; }
