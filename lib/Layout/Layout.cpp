module;

#include <cassert>

module wm.Layout;

import std;

import hyprland.config;
import hyprland.desktop;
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
import llvm.Support;

import wm.Support.Utils;

using namespace wm;

using Config::Actions::actionError;
using Config::Actions::ActionResult;
using Config::Actions::eActionErrorCode;
using Config::Actions::eActionErrorLevel;
using Hyprutils::Math::CBox;
using Hyprutils::Math::Vector2D;
using Hyprutils::Memory::CSharedPointer;
using Hyprutils::Memory::CWeakPointer;
using Hyprutils::Memory::makeUnique;
using Layout::ITarget;
using std::size_t;

static NodeBase *node_base(NodePtr node)
{
	if (!node) [[unlikely]]
		return nullptr;
	return llvm::isa<Container *>(node) ? static_cast<NodeBase *>(llvm::cast<Container *>(node))
	                                    : static_cast<NodeBase *>(llvm::cast<Tile *>(node));
}

static ContainerLayout axis_for_dir(Math::eDirection dir)
{
	return (dir == Math::DIRECTION_LEFT || dir == Math::DIRECTION_RIGHT)
	           ? ContainerLayout::Horizontal
			   : ContainerLayout::Vertical;
}

static bool is_before_dir(Math::eDirection dir)
{ return dir == Math::DIRECTION_LEFT || dir == Math::DIRECTION_UP; }

static void set_window_hidden(const PHLWINDOW &w, bool hidden)
{
	if (!w) [[unlikely]]
		return;
	if (w->isHidden() != hidden)
		w->setHidden(hidden);
}

bool wm::activate_window_in_layout(const PHLWINDOW &window)
{
	if (!window || window->isFloating() || !window->m_workspace) [[unlikely]]
		return false;
	if (auto *layout = get_layout_for_workspace(window->m_workspace)) {
		layout->activate_window(window);
		return true;
	}
	return false;
}

static TreeNode make_tile(const CSharedPointer<ITarget> &target)
{
	auto tile = std::make_unique<Tile>();
	tile->add_target(target);
	return TreeNode{std::move(tile)};
}

static bool is_ancestor(NodePtr anc, NodePtr node)
{
	if (!anc)
		return false;
	for (NodePtr cur = node; cur; cur = NodePtr{node_base(cur)->parent}) {
		if (cur == anc)
			return true;
	}
	return false;
}

static GapContext get_gap_context(const CSharedPointer<Layout::CSpace> &space)
{
	GapContext ctx{};
	if (!space) [[unlikely]]
		return ctx;
	ctx.work_area           = space->workArea();
	static auto PGAPSINDATA = CConfigValue<Config::IComplexConfigValue>("general:gaps_in");
	auto        gaps_in     = *static_cast<Config::CCssGapData *>(PGAPSINDATA.ptr());
	if (auto ws = space->workspace()) {
		if (auto rule = Config::workspaceRuleMgr()->getWorkspaceRuleFor(ws);
		    rule && rule->m_gapsIn.has_value())
			gaps_in = *rule->m_gapsIn;
	}
	ctx.left   = static_cast<double>(gaps_in.m_left);
	ctx.right  = static_cast<double>(gaps_in.m_right);
	ctx.top    = static_cast<double>(gaps_in.m_top);
	ctx.bottom = static_cast<double>(gaps_in.m_bottom);
	return ctx;
}

template <typename Fn>
static void for_each_child_box(
    const Container  *c,
    const CBox       &box,
    const GapContext &gaps,
    Fn              &&fn,
    float             precomputed_total_w = 0.F
)
{
	if (c->empty()) [[unlikely]]
		return;

	float total_w = (std::isfinite(precomputed_total_w) && precomputed_total_w > 0.F)
	                    ? precomputed_total_w
	                    : c->total_weight();
	if (!std::isfinite(total_w) || total_w <= 0.F) [[unlikely]]
		total_w = 1.F;

	bool   horiz    = c->layout == ContainerLayout::Horizontal;
	double start    = horiz ? box.x : box.y;
	double total    = horiz ? box.w : box.h;
	double wa_start = horiz ? gaps.work_area.x : gaps.work_area.y;
	double wa_end   = horiz ? (gaps.work_area.x + gaps.work_area.w)
	                        : (gaps.work_area.y + gaps.work_area.h);
	double g_before = horiz ? gaps.left : gaps.top;
	double g_after  = horiz ? gaps.right : gaps.bottom;
	double g_start  = (std::abs(start - wa_start) < 2.0) ? 0.0 : g_before;
	double g_end    = (std::abs((start + total) - wa_end) < 2.0) ? 0.0 : g_after;

	size_t n_kids     = c->size();
	double total_gaps = g_start + g_end + static_cast<double>(n_kids - 1) * (g_before + g_after);
	bool   use_gaps   = total > total_gaps;
	double usable     = use_gaps ? (total - total_gaps) : total;
	double scale      = usable / static_cast<double>(total_w);
	double offset     = start;
	double prev_u     = 0.0;
	float  cum_w      = 0.F;
	size_t idx        = 0;

	c->for_each_child([&](NodePtr child) -> bool {
		cum_w         += node_base(child)->weight;
		bool   is_last = (idx + 1 == n_kids);
		double next_offset;
		double usable_extent;
		if (is_last) {
			next_offset   = start + total;
			usable_extent = usable - prev_u;
		} else {
			double cur_u  = std::round(static_cast<double>(cum_w) * scale);
			usable_extent = cur_u - prev_u;
			next_offset   = use_gaps
			                    ? (offset + ((idx == 0) ? g_start : g_before) + usable_extent + g_after)
			                    : (start + cur_u);
			prev_u        = cur_u;
		}
		double extent = std::max(0.0, next_offset - offset);

		CBox child_box = box;
		if (horiz) {
			child_box.x = offset;
			child_box.w = extent;
		} else {
			child_box.y = offset;
			child_box.h = extent;
		}

		offset = next_offset;
		++idx;

		if constexpr (std::invocable<Fn, NodePtr, const CBox &, double>) {
			if constexpr (std::is_same_v<
			                  std::invoke_result_t<Fn, NodePtr, const CBox &, double>,
			                  bool>)
				return fn(child, child_box, usable_extent);
			else {
				fn(child, child_box, usable_extent);
				return false;
			}
		} else if constexpr (std::is_same_v<
		                         std::invoke_result_t<Fn, NodePtr, const CBox &>,
		                         bool>)
			return fn(child, child_box);
		else {
			fn(child, child_box);
			return false;
		}
	});
}

static CBox
child_box_of(const Container *c, const CBox &box, const GapContext &gaps, NodePtr child)
{
	CBox result = box;
	for_each_child_box(c, box, gaps, [&](NodePtr n, const CBox &cb) {
		if (n == child) {
			result = cb;
			return true;
		}
		return false;
	});
	return result;
}

static CBox compute_descendant_box(
    NodePtr target, NodePtr ancestor, const CBox &ancestor_box, const GapContext &gaps
)
{
	if (!target || target == ancestor)
		return ancestor_box;

	llvm::SmallVector<NodePtr, 16> path;
	for (NodePtr cur = target; cur && cur != ancestor; cur = NodePtr{node_base(cur)->parent})
		path.push_back(cur);

	CBox    box         = ancestor_box;
	NodePtr descend_cur = ancestor;
	for (size_t k = path.size(); k > 0; --k) {
		NodePtr child = path[k - 1];
		box           = child_box_of(llvm::cast<Container *>(descend_cur), box, gaps, child);
		descend_cur   = child;
	}
	return box;
}

static Tile *first_tile(NodePtr node)
{
	while (node) {
		if (auto *t = llvm::dyn_cast<Tile *>(node))
			return t;
		node = llvm::cast<Container *>(node)->first_child();
	}
	return nullptr;
}

static Tile *descend_towards(
    NodePtr           node,
    const CBox       &node_box,
    const GapContext &gaps,
    Math::eDirection  dir,
    const CBox       &src_box
)
{
	ContainerLayout axis   = axis_for_dir(dir);
	bool            before = is_before_dir(dir);
	Vector2D        src_c  = src_box.middle();
	CBox            box    = node_box;

	while (auto *c = llvm::dyn_cast_if_present<Container *>(node)) {
		if (c->layout == axis) {
			NodePtr picked = before ? c->last_child() : c->first_child();
			if (llvm::isa<Container *>(picked))
				box = child_box_of(c, box, gaps, picked);
			node = picked;
		} else {
			bool    horiz = (c->layout == ContainerLayout::Horizontal);
			double  s_min = horiz ? src_box.x : src_box.y;
			double  s_max = horiz ? (src_box.x + src_box.w) : (src_box.y + src_box.h);
			double  s_mid = horiz ? src_c.x : src_c.y;
			NodePtr best{};
			CBox    best_box{};
			double  best_overlap = -1.0;
			double  best_gap     = std::numeric_limits<double>::max();
			double  best_dist    = std::numeric_limits<double>::max();
			for_each_child_box(c, box, gaps, [&](NodePtr child, const CBox &cb) {
				double c_min = horiz ? cb.x : cb.y;
				double c_max = horiz ? (cb.x + cb.w) : (cb.y + cb.h);
				double ov    = std::min(c_max, s_max) - std::max(c_min, s_min);
				double gap   = ov > 0.0 ? 0.0 : std::max(c_min - s_max, s_min - c_max);
				double dist  = std::abs(0.5 * (c_min + c_max) - s_mid);
				bool   better = false;
				if (ov > 0.0) {
					if (best_overlap <= 0.0 || ov > best_overlap
					    || (ov == best_overlap && dist < best_dist))
						better = true;
				} else if (best_overlap <= 0.0) {
					if (gap < best_gap || (gap == best_gap && dist < best_dist))
						better = true;
				}
				if (better) {
					best_overlap = ov;
					best_gap     = gap;
					best_dist    = dist;
					best         = child;
					best_box     = cb;
				}
			});
			node = best ? best : c->first_child();
			box  = best_box;
		}
	}
	return llvm::dyn_cast_if_present<Tile *>(node);
}

static void record_focus_path(Tile *tile)
{
	NodePtr cur = NodePtr{tile};
	while (Container *p = node_base(cur)->parent) {
		p->set_last_focused(cur);
		cur = NodePtr{p};
	}
}

static Tile *last_focused_tile(NodePtr node)
{
	while (auto *c = llvm::dyn_cast_if_present<Container *>(node)) {
		NodePtr lf = c->last_focused();
		node       = lf ? lf : c->last_child();
	}
	return llvm::dyn_cast_if_present<Tile *>(node);
}

static Tile *descend_focus(NodePtr node, Math::eDirection dir)
{
	ContainerLayout axis   = axis_for_dir(dir);
	bool            before = is_before_dir(dir);

	while (auto *c = llvm::dyn_cast_if_present<Container *>(node)) {
		if (c->layout == axis) {
			node = before ? c->last_child() : c->first_child();
		} else {
			NodePtr lf = c->last_focused();
			node       = lf ? lf : c->first_child();
		}
	}
	return llvm::dyn_cast_if_present<Tile *>(node);
}

static void swap_tiles(Tile *a, Tile *b)
{
	Container *pa = a->parent;
	Container *pb = b->parent;
	assert(pa && pb);

	bool a_was_lf = (pa->last_focused() == NodePtr{a});
	bool b_was_lf = (pb->last_focused() == NodePtr{b});

	ParentPos posa = a->pos_in_parent;
	ParentPos posb = b->pos_in_parent;

	std::swap(pa->slot_at(posa), pb->slot_at(posb));

	a->parent        = pb;
	a->pos_in_parent = posb;

	b->parent        = pa;
	b->pos_in_parent = posa;

	if (pa == pb) {
		if (a_was_lf)
			pa->set_last_focused(NodePtr{a});
		else if (b_was_lf)
			pa->set_last_focused(NodePtr{b});
	} else {
		std::swap(a->weight, b->weight);
	}
}

static std::variant<std::pair<PHLWINDOW, LayoutAlgorithm *>, ActionResult>
resolve_layout(const std::optional<PHLWINDOW> &window)
{
	auto w = window.value_or(Desktop::focusState()->window());
	if (!w) [[unlikely]] {
		return actionError(
		    "No window is focused", eActionErrorLevel::ERROR, eActionErrorCode::NOT_FOUND
		);
	}
	auto *layout = get_layout_for_workspace(w->m_workspace);
	if (!layout) [[unlikely]] {
		return actionError(
		    "Active workspace is not using wm layout",
		    eActionErrorLevel::ERROR,
		    eActionErrorCode::INVALID_STATE
		);
	}
	return std::pair{std::move(w), layout};
}

void TreeNode::reset() noexcept
{
	if (auto *c = as_container())
		delete c;
	else if (auto *t = as_tile())
		delete t;
	ptr = NodePtr{};
}

Container::~Container()
{
	if (is_list())
		children.list_mode.~ListMode();
	else
		children.arr.~array();
}

NodePtr Container::first_child() const
{
	if (empty()) [[unlikely]]
		return {};
	return is_list() ? children.list_mode.list.front().get() : children.arr[0].get();
}

NodePtr Container::last_child() const
{
	if (empty()) [[unlikely]]
		return {};
	return is_list() ? children.list_mode.list.back().get() : children.arr[count - 1].get();
}

NodePtr Container::last_focused() const
{
	if (is_list()) {
		return children.list_mode.last_focused != children.list_mode.list.end()
		           ? children.list_mode.last_focused->get()
				   : NodePtr{};
	}
	return last_focused_idx < count ? children.arr[last_focused_idx].get() : NodePtr{};
}

void Container::set_last_focused(NodePtr child)
{
	assert(node_base(child)->parent == this);
	if (is_list())
		children.list_mode.last_focused = node_base(child)->pos_in_parent.it;
	else
		last_focused_idx = static_cast<uint8_t>(node_base(child)->pos_in_parent.index);
}

NodePtr Container::sibling_in_dir(NodePtr child, bool before) const
{
	if (is_list()) {
		auto it = node_base(child)->pos_in_parent.it;
		if (before)
			return it == children.list_mode.list.begin() ? NodePtr{} : std::prev(it)->get();
		auto nxt = std::next(it);
		return nxt == children.list_mode.list.end() ? NodePtr{} : nxt->get();
	}
	uint32_t idx = node_base(child)->pos_in_parent.index;
	if (before)
		return idx == 0 ? NodePtr{} : children.arr[idx - 1].get();
	return idx + 1 == count ? NodePtr{} : children.arr[idx + 1].get();
}

float Container::total_weight() const
{
	float sum = 0.F;
	for_each_child([&](NodePtr child) { sum += node_base(child)->weight; });
	return sum;
}

void Container::append_child(TreeNode child)
{
	if (!is_list() && count == inline_cap)
		transition_to_list();

	NodeBase *base = node_base(child.get());
	base->parent   = this;
	if (is_list()) {
		children.list_mode.list.push_back(std::move(child));
		base->pos_in_parent = ParentPos{std::prev(children.list_mode.list.end())};
	} else {
		uint8_t idx         = count++;
		children.arr[idx]   = std::move(child);
		base->pos_in_parent = ParentPos{static_cast<uint32_t>(idx)};
	}
}

void Container::insert_child_relative(NodePtr ref, TreeNode child, bool before)
{
	assert(node_base(ref)->parent == this);

	if (!is_list() && count == inline_cap)
		transition_to_list();

	NodeBase *base = node_base(child.get());
	base->parent   = this;
	if (is_list()) {
		auto ref_it         = node_base(ref)->pos_in_parent.it;
		auto ins_it         = before ? ref_it : std::next(ref_it);
		auto new_it         = children.list_mode.list.insert(ins_it, std::move(child));
		base->pos_in_parent = ParentPos{new_it};
	} else {
		uint32_t ref_idx = node_base(ref)->pos_in_parent.index;
		uint32_t ins_idx = before ? ref_idx : ref_idx + 1;
		for (uint32_t i = count; i > ins_idx; --i) {
			children.arr[i]                                 = std::move(children.arr[i - 1]);
			node_base(children.arr[i].get())->pos_in_parent = ParentPos{i};
		}
		children.arr[ins_idx] = std::move(child);
		base->pos_in_parent   = ParentPos{ins_idx};
		if (last_focused_idx != no_focus && ins_idx <= last_focused_idx)
			++last_focused_idx;
		count++;
	}
}

TreeNode Container::extract_child(NodePtr child)
{
	assert(node_base(child)->parent == this);

	TreeNode extracted;
	if (is_list()) {
		auto &lst    = children.list_mode.list;
		auto  it     = node_base(child)->pos_in_parent.it;
		bool  was_lf = (it == children.list_mode.last_focused);
		extracted    = std::move(*it);
		auto next_it = lst.erase(it);
		if (was_lf) {
			if (lst.empty())
				children.list_mode.last_focused = lst.end();
			else if (next_it != lst.begin())
				children.list_mode.last_focused = std::prev(next_it);
			else
				children.list_mode.last_focused = next_it;
		}
		if (lst.size() <= shrink_threshold)
			transition_to_array();
	} else {
		uint32_t idx = node_base(child)->pos_in_parent.index;
		extracted    = std::move(children.arr[idx]);
		for (uint32_t i = idx; i + 1 < count; ++i) {
			children.arr[i]                                 = std::move(children.arr[i + 1]);
			node_base(children.arr[i].get())->pos_in_parent = ParentPos{i};
		}
		--count;
		if (last_focused_idx == idx) {
			if (count == 0)
				last_focused_idx = no_focus;
			else
				last_focused_idx = static_cast<uint8_t>(idx > 0 ? idx - 1 : 0);
		} else if (last_focused_idx != no_focus && idx < last_focused_idx) {
			--last_focused_idx;
		}
	}
	node_base(extracted.get())->parent = nullptr;
	return extracted;
}

void Container::absorb_child(Container *c)
{
	assert(c->parent == this);
	float c_wt  = c->weight;
	float total = c->total_weight();
	if (!std::isfinite(total) || total <= 0.F) [[unlikely]]
		total = 1.F;

	bool    was_focused = (last_focused() == NodePtr{c});
	NodePtr c_lf        = c->last_focused();

	if (!is_list() && c->is_list() && size() - 1 + c->size() > inline_cap)
		transition_to_list();

	if (is_list() && c->is_list()) {
		auto &dst = children.list_mode.list;
		auto &src = c->children.list_mode.list;
		for (auto &child : src) {
			NodeBase *kb = node_base(child.get());
			kb->parent   = this;
			kb->weight   = std::max(1e-4F, c_wt * (kb->weight / total));
		}
		dst.splice(c->pos_in_parent.it, src);
		auto _ = extract_child(NodePtr{c});
	} else {
		auto move_into = [&](TreeNode &child) {
			NodeBase *kb = node_base(child.get());
			kb->weight   = std::max(1e-4F, c_wt * (kb->weight / total));
			insert_child_relative(NodePtr{c}, std::move(child), true);
		};
		if (c->is_list()) {
			for (auto &child : c->children.list_mode.list)
				move_into(child);
		} else {
			for (uint8_t i = 0; i < c->count; ++i)
				move_into(c->children.arr[i]);
		}
		auto _ = extract_child(NodePtr{c});
	}

	if (was_focused && c_lf)
		set_last_focused(c_lf);
}

void Container::transition_to_list()
{
	assert(!is_list());
	uint8_t                          n      = count;
	uint8_t                          lf_idx = last_focused_idx;
	std::array<TreeNode, inline_cap> tmp;
	for (uint8_t i = 0; i < n; ++i)
		tmp[i] = std::move(children.arr[i]);

	children.arr.~array();
	new (&children.list_mode) Children::ListMode{};
	children.list_mode.last_focused = children.list_mode.list.end();
	count                           = list_mode;
	last_focused_idx                = no_focus;

	for (uint8_t i = 0; i < n; ++i) {
		children.list_mode.list.push_back(std::move(tmp[i]));
		auto it                             = std::prev(children.list_mode.list.end());
		node_base(it->get())->pos_in_parent = ParentPos{it};
		if (i == lf_idx)
			children.list_mode.last_focused = it;
	}
}

void Container::transition_to_array()
{
	assert(is_list());
	assert(children.list_mode.list.size() <= inline_cap);

	std::array<TreeNode, inline_cap> tmp{};
	uint8_t                          n      = 0;
	uint8_t                          lf_idx = no_focus;
	for (auto it = children.list_mode.list.begin(); it != children.list_mode.list.end(); ++it) {
		if (it == children.list_mode.last_focused)
			lf_idx = n;
		tmp[n++] = std::move(*it);
	}

	children.list_mode.~ListMode();
	new (&children.arr) std::array<TreeNode, inline_cap>(std::move(tmp));
	count            = n;
	last_focused_idx = lf_idx;

	for (uint8_t i = 0; i < n; ++i)
		node_base(children.arr[i].get())->pos_in_parent = ParentPos{static_cast<uint32_t>(i)};
}

Tile::~Tile()
{
	if (is_list())
		targets.list_mode.~ListMode();
	else
		targets.arr.~array();
}

CSharedPointer<ITarget> Tile::active_target() const
{
	if (empty()) [[unlikely]]
		return nullptr;
	CSharedPointer<ITarget> sp =
	    is_list() ? curr_target.it->lock() : targets.arr[curr_target.index].lock();
	if (sp) [[likely]]
		return sp;
	for_each_target([&](const CWeakPointer<ITarget> &wt, bool) {
		sp = wt.lock();
		return sp != nullptr;
	});
	return sp;
}

CSharedPointer<ITarget> Tile::fallback_target(const ITarget *exclude) const
{
	if (size() <= 1)
		return nullptr;
	if (is_list()
	    && targets.list_mode.last_used != targets.list_mode.list.end()
	    && targets.list_mode.last_used->get() != exclude) {
		if (auto sp = targets.list_mode.last_used->lock())
			return sp;
	}
	CSharedPointer<ITarget> cand;
	for_each_target([&](const CWeakPointer<ITarget> &wt, bool) {
		if (wt.get() != exclude) {
			cand = wt.lock();
			return cand != nullptr;
		}
		return false;
	});
	return cand;
}

void Tile::add_target(const CSharedPointer<ITarget> &target)
{
	if (!target) [[unlikely]]
		return;

	PHLWINDOW old_win = nullptr;
	if (!empty()) {
		if (auto active = active_target())
			old_win = active->window();
	}

	if (!is_list() && count == inline_cap)
		transition_to_list();

	if (is_list()) {
		auto &lst = targets.list_mode.list;
		if (!lst.empty())
			targets.list_mode.last_used = curr_target.it;
		lst.push_back(target);
		curr_target = TargetPos{std::prev(lst.end())};
	} else {
		uint8_t idx      = count++;
		targets.arr[idx] = target;
		curr_target      = TargetPos{static_cast<uint32_t>(idx)};
	}

	PHLWINDOW new_win = target->window();
	set_window_hidden(new_win, false);
	if (old_win && old_win != new_win)
		set_window_hidden(old_win, true);
}

bool Tile::prune_expired()
{
	if (empty())
		return false;

	bool pruned = false;
	if (is_list()) {
		auto &lst      = targets.list_mode.list;
		bool  was_curr = false;
		for (auto it = lst.begin(); it != lst.end();) {
			if (it->expired()) {
				pruned = true;
				if (it == curr_target.it)
					was_curr = true;
				if (it == targets.list_mode.last_used)
					targets.list_mode.last_used = lst.end();
				it = lst.erase(it);
			} else {
				++it;
			}
		}
		if (!pruned)
			return false;
		if (lst.empty()) {
			transition_to_array();
			return true;
		}
		if (was_curr) {
			if (targets.list_mode.last_used != lst.end()) {
				curr_target                 = TargetPos{targets.list_mode.last_used};
				targets.list_mode.last_used = lst.end();
			} else {
				curr_target = TargetPos{lst.begin()};
			}
			if (auto active = curr_target.it->lock())
				set_window_hidden(active->window(), false);
		}
		if (lst.size() <= shrink_threshold)
			transition_to_array();
	} else {
		uint8_t  dst        = 0;
		uint32_t new_curr   = 0;
		bool     curr_alive = false;
		for (uint8_t i = 0; i < count; ++i) {
			if (!targets.arr[i].expired()) {
				if (i == curr_target.index) {
					new_curr   = dst;
					curr_alive = true;
				}
				if (dst != i)
					targets.arr[dst] = std::move(targets.arr[i]);
				++dst;
			} else {
				pruned = true;
			}
		}
		if (!pruned)
			return false;
		for (uint8_t i = dst; i < count; ++i)
			targets.arr[i].reset();
		count = dst;
		if (count == 0) {
			curr_target = TargetPos{0};
			return true;
		}
		curr_target = TargetPos{curr_alive ? new_curr : 0U};
		if (!curr_alive) {
			if (auto active = targets.arr[curr_target.index].lock())
				set_window_hidden(active->window(), false);
		}
	}
	return pruned;
}

void Tile::remove_target(const ITarget *raw_target)
{
	if (empty()) [[unlikely]]
		return;

	if (is_list()) {
		auto &lst = targets.list_mode.list;
		auto  it =
		    std::ranges::find_if(lst, [&](const auto &wt) { return wt.get() == raw_target; });
		if (it == lst.end()) [[unlikely]]
			return;

		bool was_curr = (it == curr_target.it);
		if (it == targets.list_mode.last_used)
			targets.list_mode.last_used = lst.end();

		auto next_it = lst.erase(it);

		if (lst.empty()) {
			transition_to_array();
			return;
		}

		if (was_curr) {
			if (targets.list_mode.last_used != lst.end() && !targets.list_mode.last_used->expired()) {
				curr_target                 = TargetPos{targets.list_mode.last_used};
				targets.list_mode.last_used = lst.end();
			} else if (next_it != lst.end() && !next_it->expired()) {
				curr_target = TargetPos{next_it};
			} else {
				auto live_it = std::ranges::find_if(lst, [](const auto &wt) { return !wt.expired(); });
				curr_target = TargetPos{live_it != lst.end() ? live_it : std::prev(lst.end())};
			}
			if (auto active = curr_target.it->lock())
				set_window_hidden(active->window(), false);
		}

		if (lst.size() <= shrink_threshold)
			transition_to_array();
	} else {
		uint8_t found = count;
		for (uint8_t i = 0; i < count; ++i) {
			if (targets.arr[i].get() == raw_target) {
				found = i;
				break;
			}
		}
		if (found == count) [[unlikely]]
			return;

		bool was_curr = (found == curr_target.index);
		for (uint8_t i = found; i + 1 < count; ++i)
			targets.arr[i] = std::move(targets.arr[i + 1]);
		targets.arr[--count].reset();

		if (count == 0) {
			curr_target = TargetPos{0};
			return;
		}

		if (was_curr) {
			uint32_t pick = static_cast<uint32_t>(found < count ? found : count - 1);
			if (targets.arr[pick].expired()) {
				for (uint8_t i = 0; i < count; ++i) {
					if (!targets.arr[i].expired()) {
						pick = i;
						break;
					}
				}
			}
			curr_target = TargetPos{pick};
			if (auto active = targets.arr[pick].lock())
				set_window_hidden(active->window(), false);
		} else if (found < curr_target.index) {
			curr_target.index--;
		}
	}
}

bool Tile::replace_target(const ITarget *old_raw, const CSharedPointer<ITarget> &replacement)
{
	if (is_list()) {
		auto &lst = targets.list_mode.list;
		auto  it =
		    std::ranges::find_if(lst, [&](const auto &wt) { return wt.get() == old_raw; });
		if (it == lst.end()) [[unlikely]]
			return false;
		bool is_curr = (it == curr_target.it);
		*it          = replacement;
		set_window_hidden(replacement->window(), !is_curr);
		return true;
	}
	for (uint8_t i = 0; i < count; ++i) {
		if (targets.arr[i].get() == old_raw) {
			bool is_curr   = (i == curr_target.index);
			targets.arr[i] = replacement;
			set_window_hidden(replacement->window(), !is_curr);
			return true;
		}
	}
	return false;
}

bool Tile::activate_target(const ITarget *raw_target, PHLWINDOW &old_win_out)
{
	if (!empty()) {
		const ITarget *curr_raw =
		    is_list() ? curr_target.it->get() : targets.arr[curr_target.index].get();
		if (curr_raw == raw_target)
			return false;
	}

	auto curr   = active_target();
	old_win_out = curr ? curr->window() : nullptr;

	if (is_list()) {
		auto &lst = targets.list_mode.list;
		auto  it =
		    std::ranges::find_if(lst, [&](const auto &wt) { return wt.get() == raw_target; });
		if (it == lst.end()) [[unlikely]]
			return false;
		targets.list_mode.last_used = curr_target.it;
		curr_target                 = TargetPos{it};
		return true;
	}
	for (uint8_t i = 0; i < count; ++i) {
		if (targets.arr[i].get() == raw_target) {
			curr_target = TargetPos{static_cast<uint32_t>(i)};
			return true;
		}
	}
	return false;
}

PHLWINDOW Tile::cycle_target(bool next, PHLWINDOW &old_win_out)
{
	if (size() <= 1)
		return nullptr;

	auto old_target = active_target();
	old_win_out     = old_target ? old_target->window() : nullptr;

	auto advance_once = [&]() {
		if (is_list()) {
			auto &lst = targets.list_mode.list;
			auto  it  = curr_target.it;
			if (next) {
				if (++it == lst.end())
					it = lst.begin();
			} else {
				if (it == lst.begin())
					it = lst.end();
				--it;
			}
			curr_target = TargetPos{it};
		} else {
			uint32_t idx = curr_target.index;
			curr_target  = TargetPos{next ? (idx + 1) % count : (idx + count - 1) % count};
		}
	};

	TargetPos saved_curr = curr_target;
	PHLWINDOW new_win    = nullptr;
	for (size_t attempts = 0, n = size(); attempts < n; ++attempts) {
		advance_once();
		CSharedPointer<ITarget> t =
		    is_list() ? curr_target.it->lock() : targets.arr[curr_target.index].lock();
		if (t && t->window()) [[likely]] {
			new_win = t->window();
			break;
		}
	}
	if (!new_win || new_win == old_win_out) {
		curr_target = saved_curr;
		return nullptr;
	}

	if (is_list())
		targets.list_mode.last_used = saved_curr.it;
	return new_win;
}

void Tile::transition_to_list()
{
	assert(!is_list());
	uint8_t                                       n        = count;
	uint32_t                                      curr_idx = curr_target.index;
	std::array<CWeakPointer<ITarget>, inline_cap> tmp;
	for (uint8_t i = 0; i < n; ++i)
		tmp[i] = std::move(targets.arr[i]);

	targets.arr.~array();
	new (&targets.list_mode) Targets::ListMode{};
	targets.list_mode.last_used = targets.list_mode.list.end();
	count                       = list_mode;

	auto curr_it = targets.list_mode.list.end();
	auto last_it = targets.list_mode.list.end();
	for (uint8_t i = 0; i < n; ++i) {
		targets.list_mode.list.push_back(std::move(tmp[i]));
		auto it = std::prev(targets.list_mode.list.end());
		if (i == curr_idx)
			curr_it = it;
		else
			last_it = it;
	}
	curr_target                 = TargetPos{curr_it};
	targets.list_mode.last_used = last_it;
}

void Tile::transition_to_array()
{
	assert(is_list());
	assert(targets.list_mode.list.size() <= inline_cap);

	std::array<CWeakPointer<ITarget>, inline_cap> tmp{};
	uint8_t                                       n        = 0;
	uint32_t                                      curr_idx = 0;
	for (auto it = targets.list_mode.list.begin(); it != targets.list_mode.list.end(); ++it) {
		if (it == curr_target.it)
			curr_idx = n;
		tmp[n++] = std::move(*it);
	}

	targets.list_mode.~ListMode();
	new (&targets.arr) std::array<CWeakPointer<ITarget>, inline_cap>(std::move(tmp));
	count       = n;
	curr_target = TargetPos{curr_idx};
}

Tile *LayoutAlgorithm::find_tile(const CSharedPointer<ITarget> &target) const
{
	if (!target) [[unlikely]]
		return nullptr;
	auto it = target_to_tile.find(target.get());
	return it != target_to_tile.end() ? it->second : nullptr;
}

void LayoutAlgorithm::prune_tile(Tile *tile)
{
	if (!tile->prune_expired())
		return;
	erase_tile_from_index(tile);
	if (!tile->empty()) {
		tile->for_each_target([&](const CWeakPointer<ITarget> &wt, bool) {
			if (const ITarget *raw = wt.get())
				target_to_tile[raw] = tile;
		});
	}
}

void LayoutAlgorithm::erase_tile_from_index(const Tile *tile)
{
	for (auto it = target_to_tile.begin(); it != target_to_tile.end();) {
		if (it->second == tile) {
			auto cur = it++;
			target_to_tile.erase(cur);
		} else {
			++it;
		}
	}
}

CBox LayoutAlgorithm::compute_node_box_in(NodePtr target_node, const GapContext &gaps) const
{
	if (!target_node) [[unlikely]]
		return {};
	return compute_descendant_box(target_node, root.get(), gaps.work_area, gaps);
}

CBox LayoutAlgorithm::compute_node_box(NodePtr target_node) const
{
	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space() || !target_node) [[unlikely]]
		return {};
	return compute_node_box_in(target_node, get_gap_context(parent_algo->space()));
}

Tile *LayoutAlgorithm::find_tile_at(const Vector2D &pos, CBox *out_box) const
{
	if (!root) [[unlikely]]
		return nullptr;
	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space()) [[unlikely]]
		return nullptr;

	GapContext gaps = get_gap_context(parent_algo->space());
	NodePtr    cur  = root.get();
	CBox       box  = gaps.work_area;

	while (auto *c = llvm::dyn_cast_if_present<Container *>(cur)) {
		bool    horiz = c->layout == ContainerLayout::Horizontal;
		double  coord = horiz ? pos.x : pos.y;
		NodePtr picked{};
		CBox    picked_box{};
		size_t  idx    = 0;
		size_t  n_kids = c->size();

		for_each_child_box(c, box, gaps, [&](NodePtr child, const CBox &cb) {
			double end = horiz ? (cb.x + cb.w) : (cb.y + cb.h);
			if (idx + 1 == n_kids || coord < end) {
				picked     = child;
				picked_box = cb;
				return true;
			}
			++idx;
			return false;
		});

		if (!picked) [[unlikely]]
			return first_tile(cur);
		cur = picked;
		box = picked_box;
	}

	if (out_box)
		*out_box = box;
	return llvm::dyn_cast_if_present<Tile *>(cur);
}

Tile *LayoutAlgorithm::find_neighbor_tile(Tile *src, Math::eDirection dir) const
{
	ContainerLayout axis   = axis_for_dir(dir);
	bool            before = is_before_dir(dir);

	NodePtr cur = NodePtr{src};
	while (Container *parent = node_base(cur)->parent) {
		if (parent->layout == axis) {
			if (NodePtr sib = parent->sibling_in_dir(cur, before)) {
				if (auto *t = llvm::dyn_cast<Tile *>(sib))
					return t;
				auto       parent_algo = m_parent.lock();
				GapContext gaps        = get_gap_context(parent_algo ? parent_algo->space() : nullptr);
				CBox       parent_box  = compute_node_box_in(NodePtr{parent}, gaps);
				CBox       sib_box{};
				CBox       cur_box{};
				int        found = 0;
				for_each_child_box(parent, parent_box, gaps, [&](NodePtr child, const CBox &cb) {
					if (child == sib) {
						sib_box = cb;
						++found;
					} else if (child == cur) {
						cur_box = cb;
						++found;
					}
					return found == 2;
				});
				CBox src_box = compute_descendant_box(NodePtr{src}, cur, cur_box, gaps);
				return descend_towards(sib, sib_box, gaps, dir, src_box);
			}
		}
		cur = NodePtr{parent};
	}
	return nullptr;
}

std::variant<std::pair<CSharedPointer<ITarget>, Tile *>, ActionResult>
LayoutAlgorithm::resolve_tile(const PHLWINDOW &window) const
{
	if (!window) [[unlikely]]
		return actionError("No window", eActionErrorLevel::ERROR, eActionErrorCode::NOT_FOUND);
	auto target = window->layoutTarget();
	if (!target) [[unlikely]] {
		return actionError(
		    "Window has no layout target",
		    eActionErrorLevel::ERROR,
		    eActionErrorCode::INVALID_STATE
		);
	}
	Tile *tile = find_tile(target);
	if (!tile) [[unlikely]] {
		return actionError(
		    "Window is not tiled in wm layout",
		    eActionErrorLevel::ERROR,
		    eActionErrorCode::NOT_FOUND
		);
	}
	return std::pair{std::move(target), tile};
}

TreeNode LayoutAlgorithm::replace_node(NodePtr old_node, TreeNode new_node)
{
	Container *p = node_base(old_node)->parent;
	if (!p) {
		TreeNode displaced                   = std::move(root);
		root                                 = std::move(new_node);
		node_base(root.get())->parent        = nullptr;
		node_base(root.get())->pos_in_parent = ParentPos{0};
		node_base(displaced.get())->parent   = nullptr;
		return displaced;
	}

	ParentPos pos       = node_base(old_node)->pos_in_parent;
	TreeNode &slot      = p->slot_at(pos);
	TreeNode  displaced = std::move(slot);
	slot                = std::move(new_node);

	NodeBase *new_base                 = node_base(slot.get());
	new_base->parent                   = p;
	new_base->pos_in_parent            = pos;
	node_base(displaced.get())->parent = nullptr;
	return displaced;
}

Container *
LayoutAlgorithm::insert_adjacent(NodePtr ref, TreeNode new_node, ContainerLayout axis, bool before)
{
	Container *parent = node_base(ref)->parent;
	if (parent && parent->layout == axis) {
		if (!parent->empty()) {
			float avg_w = parent->total_weight() / static_cast<float>(parent->size());
			if (std::isfinite(avg_w) && avg_w > 0.F)
				node_base(new_node.get())->weight = std::max(1e-4F, avg_w);
		}
		parent->insert_child_relative(ref, std::move(new_node), before);
		return parent;
	}

	auto       wrapper_up = std::make_unique<Container>(axis);
	Container *wrapper    = wrapper_up.get();
	NodeBase  *ref_base   = node_base(ref);
	wrapper->weight       = ref_base->weight;
	ref_base->weight      = 1.F;
	node_base(new_node.get())->weight = 1.F;
	TreeNode ref_owned    = replace_node(ref, TreeNode{std::move(wrapper_up)});
	if (before) {
		wrapper->append_child(std::move(new_node));
		wrapper->append_child(std::move(ref_owned));
	} else {
		wrapper->append_child(std::move(ref_owned));
		wrapper->append_child(std::move(new_node));
	}
	wrapper->set_last_focused(ref);
	return wrapper;
}

NodePtr LayoutAlgorithm::remove_node(NodePtr node)
{
	Container *p = node_base(node)->parent;
	if (p) {
		auto _ = p->extract_child(node);
		return normalize(p);
	}
	root.reset();
	return {};
}

NodePtr LayoutAlgorithm::normalize(Container *c)
{
	NodePtr affected = NodePtr{c};
	while (c) {
		if (c->empty()) {
			Container *p = c->parent;
			if (p) {
				auto _   = p->extract_child(NodePtr{c});
				affected = NodePtr{p};
			} else {
				root.reset();
				affected = NodePtr{};
			}
			c = p;
			continue;
		}

		if (c->size() == 1) {
			TreeNode   sole = c->extract_child(c->first_child());
			Container *p    = c->parent;
			float      w    = c->weight;

			if (!p) {
				root              = std::move(sole);
				NodeBase *rb      = node_base(root.get());
				rb->parent        = nullptr;
				rb->pos_in_parent = ParentPos{0};
				rb->weight        = 1.F;
				affected          = root.get();
				break;
			}

			NodePtr sole_ptr            = sole.get();
			auto    _                   = replace_node(NodePtr{c}, std::move(sole));
			node_base(sole_ptr)->weight = w;
			affected                    = sole_ptr;

			if (auto *sole_c = llvm::dyn_cast_if_present<Container *>(sole_ptr);
			    sole_c && sole_c->layout == p->layout) {
				c = sole_c;
				continue;
			}
			c = p;
			continue;
		}

		if (c->parent && c->parent->layout == c->layout) {
			Container *p = c->parent;
			p->absorb_child(c);
			affected = NodePtr{p};
			c        = p;
			continue;
		}

		break;
	}
	return affected;
}

void LayoutAlgorithm::recalculate_node(
    NodePtr           node,
    const CBox       &box,
    const GapContext &gaps,
    bool              force,
    const ITarget    *force_target,
    bool              update_hidden
)
{
	if (!node) [[unlikely]]
		return;

	if (auto *t = llvm::dyn_cast<Tile *>(node)) {
		CBox rounded = box;
		rounded.round();
		t->for_each_target([&](const CWeakPointer<ITarget> &wt, bool is_curr) {
			if (auto sp = wt.lock()) [[likely]] {
				auto w = sp->window();
				if (!w || !Fullscreen::controller()->isFullscreen(w)) {
					if (force || sp.get() == force_target || sp->position() != rounded)
						sp->setPositionGlobal(box);
				}
				if (update_hidden)
					set_window_hidden(w, !is_curr);
			}
		});
		return;
	}

	for_each_child_box(
	    llvm::cast<Container *>(node),
	    box,
	    gaps,
	    [&](NodePtr child, const CBox &cb) {
		    recalculate_node(child, cb, gaps, force, force_target, update_hidden);
	    }
	);
}

void LayoutAlgorithm::recalculate_subtree(NodePtr node, const ITarget *force_target)
{
	if (!node) [[unlikely]]
		return;
	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space()) [[unlikely]]
		return;
	GapContext gaps = get_gap_context(parent_algo->space());
	recalculate_node(node, compute_node_box_in(node, gaps), gaps, /*force=*/false, force_target);
}

void LayoutAlgorithm::recalculate(Layout::eRecalculateReason)
{
	if (!root)
		return;
	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space()) [[unlikely]]
		return;
	GapContext gaps = get_gap_context(parent_algo->space());
	recalculate_node(root.get(), gaps.work_area, gaps, /*force=*/true);
}

void LayoutAlgorithm::newTarget(CSharedPointer<ITarget> target)
{
	if (!target || find_tile(target)) [[unlikely]]
		return;

	std::optional<Math::eDirection> insert_dir;
	if (pending_insert && pending_insert->target.get() == target.get()) {
		insert_dir = pending_insert->dir;
		pending_insert.reset();
	}

	TreeNode new_tile     = make_tile(target);
	Tile    *new_tile_ptr = new_tile.as_tile();

	if (!root) {
		root                         = std::move(new_tile);
		target_to_tile[target.get()] = new_tile_ptr;
		recalculate();
		return;
	}

	Tile *ref_tile = nullptr;
	if (auto focused = Desktop::focusState()->window()) {
		if (auto ft = focused->layoutTarget(); ft && ft.get() != target.get())
			ref_tile = find_tile(ft);
	}
	if (!ref_tile)
		ref_tile = last_focused_tile(root.get());

	target_to_tile[target.get()] = new_tile_ptr;

	ContainerLayout axis   = ContainerLayout::Horizontal;
	bool            before = false;
	if (insert_dir) {
		axis   = axis_for_dir(*insert_dir);
		before = is_before_dir(*insert_dir);
	} else if (ref_tile->parent) {
		axis = ref_tile->parent->layout;
	} else if (auto parent_algo = m_parent.lock(); parent_algo && parent_algo->space()) {
		const auto &wa = parent_algo->space()->workArea();
		axis           = (wa.w >= wa.h) ? ContainerLayout::Horizontal : ContainerLayout::Vertical;
	}

	Container *affected = insert_adjacent(NodePtr{ref_tile}, std::move(new_tile), axis, before);
	if (Desktop::focusState()->window() == target->window())
		record_focus_path(new_tile_ptr);
	recalculate_subtree(NodePtr{affected}, target.get());
}

void LayoutAlgorithm::movedTarget(
    CSharedPointer<ITarget> target, std::optional<Vector2D> focalPoint
)
{
	if (!target || find_tile(target)) [[unlikely]]
		return;
	if (!focalPoint || !root || (pending_insert && pending_insert->target.get() == target.get())) {
		newTarget(std::move(target));
		return;
	}

	CBox  dst_box{};
	Tile *dst_tile = find_tile_at(*focalPoint, &dst_box);
	if (!dst_tile) [[unlikely]] {
		newTarget(std::move(target));
		return;
	}

	TreeNode new_tile     = make_tile(target);
	Tile    *new_tile_ptr = new_tile.as_tile();
	target_to_tile[target.get()] = new_tile_ptr;

	double dx = (focalPoint->x - dst_box.middle().x) / std::max(1.0, dst_box.w);
	double dy = (focalPoint->y - dst_box.middle().y) / std::max(1.0, dst_box.h);

	ContainerLayout axis   = std::abs(dx) >= std::abs(dy) ? ContainerLayout::Horizontal
	                                                      : ContainerLayout::Vertical;
	bool            before = (axis == ContainerLayout::Horizontal) ? (dx < 0) : (dy < 0);

	Container *old_parent = dst_tile->parent;
	Container *affected   = insert_adjacent(NodePtr{dst_tile}, std::move(new_tile), axis, before);
	if (Desktop::focusState()->window() == target->window())
		record_focus_path(new_tile_ptr);
	if (affected != old_parent) {
		auto       parent_algo = m_parent.lock();
		GapContext gaps        = get_gap_context(parent_algo ? parent_algo->space() : nullptr);
		recalculate_node(NodePtr{affected}, dst_box, gaps, /*force=*/false, target.get());
	} else
		recalculate_subtree(NodePtr{affected}, target.get());
}

CSharedPointer<ITarget>
LayoutAlgorithm::next_candidate_for(Tile *tile, const ITarget *old_raw) const
{
	if (auto cand = tile->fallback_target(old_raw))
		return cand;

	NodePtr cur = NodePtr{tile};
	while (Container *p = node_base(cur)->parent) {
		for (bool before : {true, false}) {
			if (NodePtr sib = p->sibling_in_dir(cur, before)) {
				if (Tile *t = first_tile(sib)) {
					if (auto active = t->active_target())
						return active;
				}
			}
		}
		cur = NodePtr{p};
	}

	return nullptr;
}

void LayoutAlgorithm::removeTarget(CSharedPointer<ITarget> target)
{
	if (!target) [[unlikely]]
		return;

	set_window_hidden(target->window(), false);

	Tile *tile = find_tile(target);
	if (!tile) [[unlikely]]
		return;

	if (auto cand = next_candidate_for(tile, target.get()))
		last_removed_candidate = RemovedCandidate{target.get(), cand};
	else
		last_removed_candidate.reset();

	target_to_tile.erase(target.get());
	tile->remove_target(target.get());
	prune_tile(tile);
	if (tile->empty()) {
		if (NodePtr affected = remove_node(NodePtr{tile}))
			recalculate_subtree(affected);
		return;
	}

	if (NodePtr{tile} == root.get() && tile->size() == 1)
		recalculate();
	else
		recalculate_subtree(NodePtr{tile});
}

CSharedPointer<ITarget> LayoutAlgorithm::getNextCandidate(CSharedPointer<ITarget> old)
{
	if (!old) [[unlikely]]
		return nullptr;

	if (last_removed_candidate && last_removed_candidate->old_target == old.get()) {
		auto cand = std::exchange(last_removed_candidate, std::nullopt)->candidate.lock();
		if (cand)
			return cand;
	}

	if (Tile *tile = find_tile(old))
		return next_candidate_for(tile, old.get());

	if (Tile *tile = find_tile_at(old->position().middle()))
		return tile->active_target();

	return nullptr;
}

void LayoutAlgorithm::resizeTarget(
    const Vector2D &delta, CSharedPointer<ITarget> target, Layout::eRectCorner corner
)
{
	if (!target) [[unlikely]]
		return;
	Tile *tile = find_tile(target);
	if (!tile) [[unlikely]]
		return;

	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space()) [[unlikely]]
		return;
	GapContext gaps = get_gap_context(parent_algo->space());

	llvm::SmallVector<NodePtr, 16> chain;
	for (NodePtr n = NodePtr{tile}; n; n = NodePtr{node_base(n)->parent})
		chain.push_back(n);

	auto find_anc_idx = [&](ContainerLayout axis) -> std::optional<size_t> {
		for (size_t i = 1; i < chain.size(); ++i) {
			auto *p = llvm::cast<Container *>(chain[i]);
			if (p->layout == axis && p->size() >= 2)
				return i;
		}
		return std::nullopt;
	};

	std::optional<size_t> h_idx =
	    (std::isfinite(delta.x) && std::abs(delta.x) >= 0.5)
	        ? find_anc_idx(ContainerLayout::Horizontal)
	        : std::nullopt;
	std::optional<size_t> v_idx =
	    (std::isfinite(delta.y) && std::abs(delta.y) >= 0.5)
	        ? find_anc_idx(ContainerLayout::Vertical)
	        : std::nullopt;
	if (!h_idx && !v_idx)
		return;

	size_t min_idx = std::min(h_idx.value_or(chain.size()), v_idx.value_or(chain.size()));
	CBox   h_box{};
	CBox   v_box{};
	CBox   cur_box = gaps.work_area;
	for (size_t k = chain.size() - 1;; --k) {
		if (h_idx && k == *h_idx)
			h_box = cur_box;
		if (v_idx && k == *v_idx)
			v_box = cur_box;
		if (k == min_idx)
			break;
		cur_box = child_box_of(llvm::cast<Container *>(chain[k]), cur_box, gaps, chain[k - 1]);
	}

	struct ResizeResult {
		Container *anc = nullptr;
		NodePtr    cur{};
		NodePtr    sib{};
		CBox       anc_box{};
		float      total_w = 0.F;
		size_t     steps   = 0;
	};

	auto resize_axis = [&](std::optional<size_t> anc_idx,
	                       const CBox           &anc_box,
	                       ContainerLayout       axis,
	                       double                d,
	                       bool                  prefer_before) -> ResizeResult {
		if (!anc_idx)
			return {};
		Container *anc = llvm::cast<Container *>(chain[*anc_idx]);
		NodePtr    cur = chain[*anc_idx - 1];

		bool    use_before = prefer_before;
		NodePtr sib        = anc->sibling_in_dir(cur, use_before);
		if (!sib) {
			use_before = !use_before;
			sib        = anc->sibling_in_dir(cur, use_before);
		}
		if (!sib) [[unlikely]]
			return {};

		double anc_ext = (axis == ContainerLayout::Horizontal) ? anc_box.w : anc_box.h;
		float  total_w = anc->total_weight();
		if (anc_ext <= 1.0 || !std::isfinite(total_w) || total_w <= 0.F) [[unlikely]]
			return {};

		float dw = static_cast<float>((d / anc_ext) * total_w);
		if (corner != Layout::CORNER_NONE && use_before)
			dw = -dw;

		NodeBase *cur_base = node_base(cur);
		NodeBase *sib_base = node_base(sib);
		float     sum      = cur_base->weight + sib_base->weight;
		if (!std::isfinite(sum) || sum <= 0.F) [[unlikely]]
			return {};
		float min_w   = std::min(0.05F * total_w, sum * 0.25F);
		float new_cur = std::clamp(cur_base->weight + dw, min_w, sum - min_w);
		if (!std::isfinite(new_cur) || new_cur == cur_base->weight)
			return {};

		cur_base->weight = new_cur;
		sib_base->weight = sum - new_cur;
		return {anc, cur, sib, anc_box, total_w, *anc_idx};
	};

	bool prefer_left = (corner == Layout::CORNER_TOPLEFT || corner == Layout::CORNER_BOTTOMLEFT);
	bool prefer_up   = (corner == Layout::CORNER_TOPLEFT || corner == Layout::CORNER_TOPRIGHT);

	ResizeResult rh = resize_axis(h_idx, h_box, ContainerLayout::Horizontal, delta.x, prefer_left);
	ResizeResult rv = resize_axis(v_idx, v_box, ContainerLayout::Vertical, delta.y, prefer_up);

	const ResizeResult *top = nullptr;
	if (rh.anc && rv.anc)
		top = (rh.steps > rv.steps) ? &rh : &rv;
	else if (rh.anc)
		top = &rh;
	else if (rv.anc)
		top = &rv;

	if (!top)
		return;

	int updated = 0;
	for_each_child_box(
	    top->anc,
	    top->anc_box,
	    gaps,
	    [&](NodePtr child, const CBox &cb) {
		    if (child == top->cur || child == top->sib) {
			    recalculate_node(
			        child, cb, gaps, /*force=*/false, nullptr, /*update_hidden=*/false
			    );
			    return ++updated == 2;
		    }
		    return false;
	    },
	    top->total_w
	);
}

Config::ErrorResult LayoutAlgorithm::layoutMsg(const std::string_view &) { return {}; }

std::optional<Vector2D> LayoutAlgorithm::predictSizeForNewTarget()
{
	auto parent_algo = m_parent.lock();
	if (!parent_algo || !parent_algo->space()) [[unlikely]]
		return std::nullopt;
	GapContext  gaps = get_gap_context(parent_algo->space());
	const CBox &wa   = gaps.work_area;
	if (!root)
		return wa.size();

	Tile *ref_tile = nullptr;
	if (auto focused = Desktop::focusState()->window()) {
		if (auto ft = focused->layoutTarget())
			ref_tile = find_tile(ft);
	}
	if (!ref_tile)
		ref_tile = last_focused_tile(root.get());
	if (!ref_tile) [[unlikely]]
		return wa.size();

	if (Container *p = ref_tile->parent) {
		CBox   p_box  = compute_node_box_in(NodePtr{p}, gaps);
		double n      = static_cast<double>(p->size() + 1);
		bool   horiz  = p->layout == ContainerLayout::Horizontal;
		double g_tot  = horiz ? (gaps.left + gaps.right) : (gaps.top + gaps.bottom);
		double usable = std::max(0.0, (horiz ? p_box.w : p_box.h) - (n - 1.0) * g_tot);
		if (horiz)
			return Vector2D{std::round(usable / n), p_box.h};
		return Vector2D{p_box.w, std::round(usable / n)};
	}

	if (wa.w >= wa.h)
		return Vector2D{std::round(std::max(0.0, wa.w - gaps.left - gaps.right) / 2.0), wa.h};
	return Vector2D{wa.w, std::round(std::max(0.0, wa.h - gaps.top - gaps.bottom) / 2.0)};
}

void LayoutAlgorithm::swapTargets(CSharedPointer<ITarget> a, CSharedPointer<ITarget> b)
{
	if (!a || !b || a == b) [[unlikely]]
		return;
	Tile *ta = find_tile(a);
	Tile *tb = find_tile(b);
	if (!ta && !tb) [[unlikely]]
		return;
	if (ta == tb)
		return;

	if (ta) {
		ta->replace_target(a.get(), b);
		target_to_tile.erase(a.get());
		target_to_tile[b.get()] = ta;
		if (!tb)
			set_window_hidden(a->window(), false);
	}
	if (tb) {
		tb->replace_target(b.get(), a);
		if (!ta)
			target_to_tile.erase(b.get());
		target_to_tile[a.get()] = tb;
		if (!ta)
			set_window_hidden(b->window(), false);
	}
	if (ta)
		recalculate_subtree(NodePtr{ta}, b.get());
	if (tb)
		recalculate_subtree(NodePtr{tb}, a.get());
}

void LayoutAlgorithm::activate_window(const PHLWINDOW &window)
{
	if (!window) [[unlikely]]
		return;
	auto target = window->layoutTarget();
	if (!target) [[unlikely]]
		return;
	Tile *tile = find_tile(target);
	if (!tile)
		return;

	record_focus_path(tile);

	PHLWINDOW old_win = nullptr;
	if (!tile->activate_target(target.get(), old_win)) {
		set_window_hidden(window, false);
		return;
	}

	set_window_hidden(window, false);
	if (old_win && old_win != window)
		set_window_hidden(old_win, true);
	g_pHyprRenderer->damageWindow(window);
}

Tile *LayoutAlgorithm::entry_tile(Math::eDirection dir) const
{ return root ? descend_focus(root.get(), dir) : nullptr; }

bool LayoutAlgorithm::is_sole_tiled_target(const CSharedPointer<ITarget> &target) const
{
	if (!target) [[unlikely]]
		return false;
	auto *t = root.as_tile();
	if (!t || find_tile(target) != t)
		return false;
	if (target_to_tile.size() == 1) [[likely]]
		return true;
	size_t live = 0;
	t->for_each_target([&](const CWeakPointer<ITarget> &wt, bool) {
		if (!wt.expired())
			++live;
		return live > 1;
	});
	return live == 1;
}

Tile *LayoutAlgorithm::find_focus_neighbor(const PHLWINDOW &window, Math::eDirection dir) const
{
	if (!window) [[unlikely]]
		return nullptr;
	auto target = window->layoutTarget();
	if (!target) [[unlikely]]
		return nullptr;
	Tile *src = find_tile(target);
	if (!src)
		return nullptr;

	ContainerLayout axis   = axis_for_dir(dir);
	bool            before = is_before_dir(dir);

	NodePtr cur = NodePtr{src};
	while (Container *parent = node_base(cur)->parent) {
		if (parent->layout == axis) {
			if (NodePtr sib = parent->sibling_in_dir(cur, before))
				return descend_focus(sib, dir);
		}
		cur = NodePtr{parent};
	}
	return nullptr;
}

ActionResult
LayoutAlgorithm::move_window(const PHLWINDOW &window, Math::eDirection dir, bool force_new_tile)
{
	auto resolved = resolve_tile(window);
	if (auto *err = std::get_if<ActionResult>(&resolved)) [[unlikely]]
		return *err;
	auto &[target, src_tile] = std::get<std::pair<CSharedPointer<ITarget>, Tile *>>(resolved);

	prune_tile(src_tile);

	ContainerLayout axis   = axis_for_dir(dir);
	bool            before = is_before_dir(dir);

	if (!force_new_tile) {
		if (Tile *dst_tile = find_neighbor_tile(src_tile, dir)) {
			src_tile->remove_target(target.get());
			dst_tile->add_target(target);
			target_to_tile[target.get()] = dst_tile;
			NodePtr affected{};
			if (src_tile->empty())
				affected = remove_node(NodePtr{src_tile});
			record_focus_path(dst_tile);
			if (affected)
				recalculate_subtree(affected);
			if (!is_ancestor(affected, NodePtr{dst_tile}))
				target->setPositionGlobal(compute_node_box(NodePtr{dst_tile}));
			focus_and_raise_window(window, false);
			return {};
		}
	}

	if (src_tile->size() > 1) {
		src_tile->remove_target(target.get());
		TreeNode new_tile            = make_tile(target);
		Tile    *new_tile_ptr        = new_tile.as_tile();
		target_to_tile[target.get()] = new_tile_ptr;
		Container *affected = insert_adjacent(NodePtr{src_tile}, std::move(new_tile), axis, before);
		record_focus_path(new_tile_ptr);
		recalculate_subtree(NodePtr{affected});
		focus_and_raise_window(window, false);
		return {};
	}

	Container *parent = src_tile->parent;
	if (!parent)
		return {};

	Container *target_container = nullptr;
	if (parent->layout == axis) {
		if (parent->sibling_in_dir(NodePtr{src_tile}, before) || !parent->parent)
			return {};
		target_container = parent->parent;
	} else {
		target_container = parent;
	}

	// Move `src_tile` directly without allocating a replacement Tile.
	TreeNode moved_tile = parent->extract_child(NodePtr{src_tile});
	src_tile->weight    = 1.F;
	Container *affected =
	    insert_adjacent(NodePtr{target_container}, std::move(moved_tile), axis, before);
	NodePtr norm = normalize(parent);

	record_focus_path(src_tile);
	NodePtr recalc = is_ancestor(NodePtr{affected}, NodePtr{src_tile})
	                     ? NodePtr{affected}
	                     : (norm ? norm : root.get());
	recalculate_subtree(recalc);
	focus_and_raise_window(window, false);
	return {};
}

static void snap_child_weights_to_extents(Container *c, const CBox &box, const GapContext &gaps)
{
	if (c->size() < 2)
		return;

	float total_w = c->total_weight();
	if (!std::isfinite(total_w) || total_w <= 0.F)
		return;

	llvm::SmallVector<std::pair<NodePtr, double>, 8> extents;
	extents.reserve(c->size());
	double sum_ext = 0.0;
	bool   valid   = true;
	for_each_child_box(
	    c,
	    box,
	    gaps,
	    [&](NodePtr child, const CBox &, double usable_ext) {
		    if (!std::isfinite(usable_ext) || usable_ext <= 0.0) {
			    valid = false;
			    return true;
		    }
		    extents.emplace_back(child, usable_ext);
		    sum_ext += usable_ext;
		    return false;
	    },
	    total_w
	);

	if (!valid || !std::isfinite(sum_ext) || sum_ext <= 0.0)
		return;

	double factor = static_cast<double>(total_w) / sum_ext;
	for (auto &[child, ext] : extents)
		node_base(child)->weight = static_cast<float>(ext * factor);
}

ActionResult LayoutAlgorithm::swap_tile(const PHLWINDOW &window, Math::eDirection dir)
{
	auto resolved = resolve_tile(window);
	if (auto *err = std::get_if<ActionResult>(&resolved)) [[unlikely]]
		return *err;
	auto *src_tile = std::get<std::pair<CSharedPointer<ITarget>, Tile *>>(resolved).second;

	Tile *dst_tile = find_neighbor_tile(src_tile, dir);
	if (!dst_tile || dst_tile == src_tile)
		return {};

	auto       parent_algo = m_parent.lock();
	bool       has_space   = parent_algo && parent_algo->space();
	GapContext gaps        = has_space ? get_gap_context(parent_algo->space()) : GapContext{};
	bool       same_parent = (src_tile->parent == dst_tile->parent);
	CBox       c_box{};

	if (has_space && same_parent) {
		c_box = compute_node_box_in(NodePtr{src_tile->parent}, gaps);
		snap_child_weights_to_extents(src_tile->parent, c_box, gaps);
	}

	swap_tiles(src_tile, dst_tile);
	record_focus_path(src_tile);

	if (has_space) {
		if (same_parent) {
			recalculate_node(NodePtr{src_tile->parent}, c_box, gaps);
		} else {
			recalculate_node(
			    NodePtr{src_tile}, compute_node_box_in(NodePtr{src_tile}, gaps), gaps
			);
			recalculate_node(
			    NodePtr{dst_tile}, compute_node_box_in(NodePtr{dst_tile}, gaps), gaps
			);
		}
	}
	focus_and_raise_window(window, false);
	return {};
}

ActionResult LayoutAlgorithm::focus_in_tile(const PHLWINDOW &window, bool next)
{
	auto resolved = resolve_tile(window);
	if (auto *err = std::get_if<ActionResult>(&resolved)) [[unlikely]]
		return *err;
	auto *tile = std::get<std::pair<CSharedPointer<ITarget>, Tile *>>(resolved).second;
	if (Fullscreen::controller()->isFullscreen(window))
		return {};

	PHLWINDOW old_win = nullptr;
	PHLWINDOW new_win = tile->cycle_target(next, old_win);
	if (!new_win)
		return {};

	record_focus_path(tile);
	if (old_win && old_win != new_win)
		set_window_hidden(old_win, true);
	set_window_hidden(new_win, false);
	focus_and_raise_window(new_win, false);
	g_pHyprRenderer->damageWindow(new_win);
	return {};
}

LayoutAlgorithm *wm::get_layout_for_space(const CSharedPointer<Layout::CSpace> &space)
{
	if (!space || !space->algorithm()) [[unlikely]]
		return nullptr;
	return dynamic_cast<LayoutAlgorithm *>(space->algorithm()->tiledAlgo().get());
}

LayoutAlgorithm *wm::get_layout_for_workspace(const PHLWORKSPACE &ws)
{ return ws ? get_layout_for_space(ws->space()) : nullptr; }

ScopedPendingInsert::ScopedPendingInsert(
    const CSharedPointer<ITarget> &target, Math::eDirection dir
)
{
	if (!target)
		return;
	weak_space = target->space();
	if (auto *layout = get_layout_for_space(weak_space.lock()))
		layout->set_pending_insert(PendingInsert{target, dir});
}

ScopedPendingInsert::~ScopedPendingInsert()
{
	if (auto *layout = get_layout_for_space(weak_space.lock()))
		layout->set_pending_insert(std::nullopt);
}

static bool is_above_all_tiled(const PHLWINDOW &fs_win, const PHLWORKSPACE &ws)
{
	bool seen_fs = false;
	for (const auto &w : Desktop::windowState()->windows()) {
		if (w == fs_win) {
			seen_fs = true;
			continue;
		}
		if (!seen_fs)
			continue;
		if (w->m_workspace == ws
		    && w->mapped()
		    && !w->isHidden()
		    && !w->isFloating()
		    && !Fullscreen::controller()->isFullscreen(w)) {
			return false;
		}
	}
	return seen_fs;
}

ActionResult wm::focus_dispatch(Math::eDirection dir)
{
	auto cur_window = Desktop::focusState()->window();
	if (!cur_window || !cur_window->mapped() || !cur_window->acceptsInput())
		return Config::Actions::moveFocus(dir);

	bool cur_fs = Fullscreen::controller()->isFullscreen(cur_window);
	if (!cur_fs && cur_window->isFloating())
		return Config::Actions::moveFocus(dir);

	auto cur_monitor =
	    cur_window->m_monitor ? cur_window->m_monitor.lock() : Desktop::focusState()->monitor();
	if (!cur_monitor) [[unlikely]]
		return Config::Actions::moveFocus(dir);

	if (!cur_fs) {
		auto *layout = get_layout_for_workspace(cur_window->m_workspace);
		if (!layout)
			return Config::Actions::moveFocus(dir);
		if (Tile *dst = layout->find_focus_neighbor(cur_window, dir)) {
			if (auto t = dst->active_target(); t && t->window()) [[likely]] {
				record_focus_path(dst);
				focus_and_raise_window(t->window(), false);
				return {};
			}
		}
	}

	auto next_mon = State::monitorState()->query().relativeTo(cur_monitor).inDirection(dir).run();
	if (!next_mon || next_mon == cur_monitor)
		return {};

	auto next_ws = next_mon->m_activeSpecialWorkspace ? next_mon->m_activeSpecialWorkspace
	                                                  : next_mon->m_activeWorkspace;

	PHLWINDOW target_win  = nullptr;
	Tile     *target_tile = nullptr;
	if (next_ws) {
		if (Fullscreen::controller()->hasFullscreen(next_ws)) {
			if (auto fs_win = Fullscreen::controller()->getFullscreenWindow(next_ws);
			    fs_win
			    && fs_win->mapped()
			    && fs_win->acceptsInput()
			    && is_above_all_tiled(fs_win, next_ws)) {
				target_win = fs_win;
			}
		}
		if (!target_win) {
			if (auto *next_layout = get_layout_for_workspace(next_ws)) {
				if (Tile *t = next_layout->entry_tile(dir)) {
					if (auto target = t->active_target()) {
						if (auto w = target->window();
						    w
						    && w->mapped()
						    && !w->isHidden()
						    && (w->acceptsInput() || w->isBlockedByFullscreen())) {
							target_win  = w;
							target_tile = t;
						}
					}
				}
			}
		}
	}

	if (!target_win) {
		if (Desktop::focusState()->monitor() != cur_monitor)
			Desktop::focusState()->rawMonitorFocus(cur_monitor);
		return Config::Actions::moveFocus(dir);
	}

	static auto PNOWARPS = CConfigValue<Config::INTEGER>("cursor:no_warps");

	if (target_tile)
		record_focus_path(target_tile);
	Desktop::windowState()->raise(target_win);
	if (!*PNOWARPS)
		target_win->warpCursor();
	focus_and_raise_window(target_win, false);
	Desktop::focusState()->rawMonitorFocus(next_mon);
	return {};
}

ActionResult wm::move_window_dispatch(
    const std::optional<PHLWINDOW> &window, Math::eDirection dir, bool force_new_tile
)
{
	auto w = window.value_or(Desktop::focusState()->window());
	if (!w) [[unlikely]] {
		return actionError(
		    "No window is focused", eActionErrorLevel::ERROR, eActionErrorCode::NOT_FOUND
		);
	}
	if (w->isFloating()) {
		auto target = w->layoutTarget();
		if (!target) [[unlikely]] {
			return actionError(
			    "Window has no layout target",
			    eActionErrorLevel::ERROR,
			    eActionErrorCode::INVALID_STATE
			);
		}
		ScopedPendingInsert pending{target, dir};
		return Config::Actions::floatWindow(
		    Config::Actions::eTogglableAction::TOGGLE_ACTION_DISABLE, w
		);
	}
	auto *layout = get_layout_for_workspace(w->m_workspace);
	if (!layout) [[unlikely]] {
		return actionError(
		    "Active workspace is not using wm layout",
		    eActionErrorLevel::ERROR,
		    eActionErrorCode::INVALID_STATE
		);
	}
	return layout->move_window(w, dir, force_new_tile);
}

ActionResult wm::swap_tile_dispatch(Math::eDirection dir, const std::optional<PHLWINDOW> &window)
{
	auto res = resolve_layout(window);
	if (auto *err = std::get_if<ActionResult>(&res)) [[unlikely]]
		return *err;
	auto &[w, layout] = std::get<std::pair<PHLWINDOW, LayoutAlgorithm *>>(res);
	return layout->swap_tile(w, dir);
}

ActionResult wm::focus_in_tile_dispatch(const std::optional<PHLWINDOW> &window, bool next)
{
	auto res = resolve_layout(window);
	if (auto *err = std::get_if<ActionResult>(&res)) [[unlikely]]
		return *err;
	auto &[w, layout] = std::get<std::pair<PHLWINDOW, LayoutAlgorithm *>>(res);
	return layout->focus_in_tile(w, next);
}

ActionResult wm::toggle_container_layout_dispatch(const std::optional<PHLWINDOW> &)
{
	// TODO: implement container layout toggling
	return {};
}

bool wm::register_layout(void *handle)
{
	on_before_focus_window = &activate_window_in_layout;
	return HyprlandAPI::addTiledAlgo(handle, "wm", &typeid(LayoutAlgorithm), []() {
		return makeUnique<LayoutAlgorithm>();
	});
}

void wm::unregister_layout(void *handle)
{
	on_before_focus_window = nullptr;
	HyprlandAPI::removeAlgo(handle, "wm");
}
