export module wm.Layout;

import std;

import hyprland.config;
import hyprland.desktop;
import hyprland.helpers;
import hyprland.layout;
import hyprland.workspace;
import hyprutils.math;
import hyprutils.memory;
import llvm.Support;

using Config::Actions::ActionResult;
using Hyprutils::Math::CBox;
using Hyprutils::Math::Vector2D;
using Hyprutils::Memory::CSharedPointer;
using Hyprutils::Memory::CWeakPointer;
using Layout::ITarget;
using std::size_t;
using std::uint32_t;
using std::uint8_t;

export namespace wm {
struct Container;
struct Tile;
} // namespace wm

export namespace llvm {

template <>
struct PointerLikeTypeTraits<wm::Container *> {
	static void          *getAsVoidPointer(wm::Container *p) { return p; }
	static wm::Container *getFromVoidPointer(void *p) { return static_cast<wm::Container *>(p); }
	static constexpr int  NumLowBitsAvailable = 6;
};

template <>
struct PointerLikeTypeTraits<wm::Tile *> {
	static void         *getAsVoidPointer(wm::Tile *p) { return p; }
	static wm::Tile     *getFromVoidPointer(void *p) { return static_cast<wm::Tile *>(p); }
	static constexpr int NumLowBitsAvailable = 6;
};

} // namespace llvm

export namespace wm {

enum class ContainerLayout : uint8_t { Horizontal, Vertical };

struct GapContext {
	CBox   work_area{};
	double left   = 0.0;
	double right  = 0.0;
	double top    = 0.0;
	double bottom = 0.0;
};

struct PendingInsert {
	CWeakPointer<ITarget> target;
	Math::eDirection      dir;
};

using NodePtr = llvm::PointerUnion<Container *, Tile *>;
static_assert(sizeof(NodePtr) == 8);

/// 8-byte move-only RAII owner around `llvm::PointerUnion<Container *, Tile *>`.
struct TreeNode {
	NodePtr ptr{};

	TreeNode() = default;
	TreeNode(std::nullptr_t) : ptr() {}
	explicit TreeNode(std::unique_ptr<Container> c) : ptr(c.release()) {}
	explicit TreeNode(std::unique_ptr<Tile> t) : ptr(t.release()) {}

	TreeNode(TreeNode &&other) noexcept : ptr(std::exchange(other.ptr, NodePtr{})) {}
	TreeNode &operator=(TreeNode &&other) noexcept
	{
		if (this != &other) {
			reset();
			ptr = std::exchange(other.ptr, NodePtr{});
		}
		return *this;
	}

	TreeNode(const TreeNode &)            = delete;
	TreeNode &operator=(const TreeNode &) = delete;

	~TreeNode() { reset(); }

	void reset() noexcept;

	[[nodiscard]] NodePtr    get() const noexcept { return ptr; }
	[[nodiscard]] explicit   operator bool() const noexcept { return !ptr.isNull(); }
	[[nodiscard]] Container *as_container() const noexcept
	{ return llvm::dyn_cast_if_present<Container *>(ptr); }
	[[nodiscard]] Tile *as_tile() const noexcept { return llvm::dyn_cast_if_present<Tile *>(ptr); }
};
static_assert(sizeof(TreeNode) == 8);

/// Position of a `Container` or `Tile` inside its parent `Container`'s children storage.
union ParentPos {
	uint32_t                      index;
	std::list<TreeNode>::iterator it;

	ParentPos() : index(0) {}
	explicit ParentPos(uint32_t i) : index(i) {}
	explicit ParentPos(std::list<TreeNode>::iterator iter) : it(iter) {}
};
static_assert(sizeof(ParentPos) == 8);

/// Position of a target inside a `Tile`'s targets storage.
union TargetPos {
	uint32_t                                   index;
	std::list<CWeakPointer<ITarget>>::iterator it;

	TargetPos() : index(0) {}
	explicit TargetPos(uint32_t i) : index(i) {}
	explicit TargetPos(std::list<CWeakPointer<ITarget>>::iterator iter) : it(iter) {}
};
static_assert(sizeof(TargetPos) == 8);

struct NodeBase {
	Container *parent = nullptr;
	ParentPos  pos_in_parent{};
	float      weight = 1.F;
	uint8_t    count  = 0;

protected:
	// User-provided constructor makes NodeBase non-POD for Itanium layout so derived members
	// pack into the 3-byte tail padding.
	NodeBase() {}
};

// TODO: allocation design
struct alignas(64) Container : NodeBase {
	static constexpr uint8_t inline_cap       = 5;
	static constexpr uint8_t shrink_threshold = inline_cap / 2;
	static constexpr uint8_t list_mode        = 0xFF;
	static constexpr uint8_t no_focus         = 0xFF;

	ContainerLayout layout           = ContainerLayout::Horizontal;
	uint8_t         last_focused_idx = no_focus;

	union Children {
		std::array<TreeNode, inline_cap> arr;
		struct ListMode {
			std::list<TreeNode>           list;
			std::list<TreeNode>::iterator last_focused;
		} list_mode;

		Children() : arr{} {}
		~Children() {}
	} children;

	Container() = default;
	explicit Container(ContainerLayout l) : layout(l) {}
	~Container();

	Container(const Container &)            = delete;
	Container &operator=(const Container &) = delete;

	[[nodiscard]] bool   is_list() const { return count == list_mode; }
	[[nodiscard]] size_t size() const
	{ return is_list() ? children.list_mode.list.size() : count; }
	[[nodiscard]] bool empty() const { return size() == 0; }

	[[nodiscard]] NodePtr first_child() const;
	[[nodiscard]] NodePtr last_child() const;
	[[nodiscard]] NodePtr last_focused() const;
	[[nodiscard]] NodePtr sibling_in_dir(NodePtr child, bool before) const;
	[[nodiscard]] float   total_weight() const;

	void set_last_focused(NodePtr child);

	[[nodiscard]] TreeNode &slot_at(ParentPos pos)
	{ return is_list() ? *pos.it : children.arr[pos.index]; }

	void     append_child(TreeNode child);
	void     insert_child_relative(NodePtr ref, TreeNode child, bool before);
	TreeNode extract_child(NodePtr child);
	void     absorb_child(Container *child_container);

	void transition_to_list();
	void transition_to_array();

	template <typename Fn>
	void for_each_child(Fn &&fn) const
	{
		auto visit = [&](NodePtr child) -> bool {
			if constexpr (std::is_same_v<std::invoke_result_t<Fn, NodePtr>, bool>)
				return fn(child);
			else {
				fn(child);
				return false;
			}
		};
		if (is_list()) {
			for (const auto &child : children.list_mode.list) {
				if (visit(child.get()))
					return;
			}
		} else {
			for (uint8_t i = 0; i < count; ++i) {
				if (visit(children.arr[i].get()))
					return;
			}
		}
	}
};
static_assert(sizeof(Container) == 64);
static_assert(alignof(Container) >= (1 << 6));

// TODO: allocation design
struct alignas(64) Tile : NodeBase {
	static constexpr uint8_t inline_cap       = 2;
	static constexpr uint8_t shrink_threshold = inline_cap / 2;
	static constexpr uint8_t list_mode        = 0xFF;

	TargetPos curr_target{};

	union Targets {
		std::array<CWeakPointer<ITarget>, inline_cap> arr;
		struct ListMode {
			std::list<CWeakPointer<ITarget>>           list;
			std::list<CWeakPointer<ITarget>>::iterator last_used;
		} list_mode;

		Targets() : arr{} {}
		~Targets() {}
	} targets;

	Tile() = default;
	~Tile();

	Tile(const Tile &)            = delete;
	Tile &operator=(const Tile &) = delete;

	[[nodiscard]] bool   is_list() const { return count == list_mode; }
	[[nodiscard]] size_t size() const { return is_list() ? targets.list_mode.list.size() : count; }
	[[nodiscard]] bool   empty() const { return size() == 0; }

	[[nodiscard]] CSharedPointer<ITarget> active_target() const;
	[[nodiscard]] CSharedPointer<ITarget> fallback_target(const ITarget *exclude) const;

	void add_target(const CSharedPointer<ITarget> &target);
	void remove_target(const ITarget *raw_target);
	bool prune_expired();
	bool replace_target(const ITarget *old_raw, const CSharedPointer<ITarget> &replacement);
	bool activate_target(const ITarget *raw_target, PHLWINDOW &old_win_out);
	PHLWINDOW cycle_target(bool next, PHLWINDOW &old_win_out);

	void transition_to_list();
	void transition_to_array();

	template <typename Fn>
	void for_each_target(Fn &&fn) const
	{
		auto visit = [&](const CWeakPointer<ITarget> &wt, bool is_curr) -> bool {
			if constexpr (
			    std::is_same_v<std::invoke_result_t<Fn, const CWeakPointer<ITarget> &, bool>, bool>
			)
				return fn(wt, is_curr);
			else {
				fn(wt, is_curr);
				return false;
			}
		};
		if (is_list()) {
			for (auto it = targets.list_mode.list.begin(); it != targets.list_mode.list.end();
			     ++it) {
				if (visit(*it, it == curr_target.it))
					return;
			}
		} else {
			for (uint8_t i = 0; i < count; ++i) {
				if (visit(targets.arr[i], i == curr_target.index))
					return;
			}
		}
	}
};
static_assert(sizeof(Tile) == 64);
static_assert(alignof(Tile) >= (1 << 6));

class LayoutAlgorithm final : public Layout::ITiledAlgorithm {
public:
	LayoutAlgorithm()  = default;
	~LayoutAlgorithm() = default;

	void newTarget(CSharedPointer<Layout::ITarget> target) override;
	void movedTarget(
	    CSharedPointer<Layout::ITarget> target, std::optional<Vector2D> focalPoint = std::nullopt
	) override;
	void removeTarget(CSharedPointer<Layout::ITarget> target) override;

	void resizeTarget(
	    const Vector2D                 &delta,
	    CSharedPointer<Layout::ITarget> target,
	    Layout::eRectCorner             corner = Layout::CORNER_NONE
	) override;
	void
	recalculate(Layout::eRecalculateReason reason = Layout::RECALCULATE_REASON_UNKNOWN) override;

	CSharedPointer<Layout::ITarget> getNextCandidate(CSharedPointer<Layout::ITarget> old) override;

	Config::ErrorResult     layoutMsg(const std::string_view &sv) override;
	std::optional<Vector2D> predictSizeForNewTarget() override;

	void
	swapTargets(CSharedPointer<Layout::ITarget> a, CSharedPointer<Layout::ITarget> b) override;
	void moveTargetInDirection(
	    CSharedPointer<Layout::ITarget>, Math::eDirection, bool
	) override {}

	std::optional<std::string> layoutName() const override { return "wm"; }

	/// Ensure `window` is the active (visible) target in its tile and update ancestor focus history.
	void activate_window(const PHLWINDOW &window);

	[[nodiscard]] Tile *entry_tile(Math::eDirection dir) const;
	[[nodiscard]] Tile *find_focus_neighbor(const PHLWINDOW &window, Math::eDirection dir) const;
	[[nodiscard]] bool  is_sole_tiled_target(const CSharedPointer<ITarget> &target) const;
	void                set_pending_insert(std::optional<PendingInsert> pending)
	{ pending_insert = std::move(pending); }

	ActionResult move_window(const PHLWINDOW &window, Math::eDirection dir, bool force_new_tile);
	ActionResult swap_tile(const PHLWINDOW &window, Math::eDirection dir);
	ActionResult focus_in_tile(const PHLWINDOW &window, bool next);

private:
	struct RemovedCandidate {
		const ITarget        *old_target = nullptr;
		CWeakPointer<ITarget> candidate{};
	};

	TreeNode                                         root{};
	std::optional<PendingInsert>                     pending_insert{};
	std::optional<RemovedCandidate>                  last_removed_candidate{};
	llvm::SmallDenseMap<const ITarget *, Tile *, 16> target_to_tile{};

	Tile *find_tile(const CSharedPointer<ITarget> &target) const;
	Tile *find_tile_at(const Vector2D &pos, CBox *out_box = nullptr) const;
	Tile *find_neighbor_tile(Tile *src, Math::eDirection dir) const;

	CBox compute_node_box(NodePtr target_node) const;
	CBox compute_node_box_in(NodePtr target_node, const GapContext &gaps) const;
	void recalculate_node(
	    NodePtr           node,
	    const CBox       &box,
	    const GapContext &gaps,
	    bool              force         = false,
	    const ITarget    *force_target  = nullptr,
	    bool              update_hidden = true
	);
	void recalculate_subtree(NodePtr node, const ITarget *force_target = nullptr);

	CSharedPointer<ITarget> next_candidate_for(Tile *tile, const ITarget *old_raw) const;
	void                    prune_tile(Tile *tile);
	void                    erase_tile_from_index(const Tile *tile);

	std::variant<std::pair<CSharedPointer<ITarget>, Tile *>, ActionResult>
	resolve_tile(const PHLWINDOW &window) const;

	TreeNode   replace_node(NodePtr old_node, TreeNode new_node);
	Container *insert_adjacent(NodePtr ref, TreeNode new_node, ContainerLayout axis, bool before);
	NodePtr    remove_node(NodePtr node);
	NodePtr    normalize(Container *container);
};

LayoutAlgorithm *get_layout_for_space(const CSharedPointer<Layout::CSpace> &space);
LayoutAlgorithm *get_layout_for_workspace(const PHLWORKSPACE &ws);
bool             activate_window_in_layout(const PHLWINDOW &window);

struct ScopedPendingInsert {
	CWeakPointer<Layout::CSpace> weak_space{};

	ScopedPendingInsert() = default;
	ScopedPendingInsert(const CSharedPointer<ITarget> &target, Math::eDirection dir);
	~ScopedPendingInsert();

	ScopedPendingInsert(const ScopedPendingInsert &)            = delete;
	ScopedPendingInsert &operator=(const ScopedPendingInsert &) = delete;
};
ActionResult     focus_dispatch(Math::eDirection dir);
ActionResult     move_window_dispatch(
    const std::optional<PHLWINDOW> &window, Math::eDirection dir, bool force_new_tile
);
ActionResult swap_tile_dispatch(Math::eDirection dir, const std::optional<PHLWINDOW> &window = {});
ActionResult focus_in_tile_dispatch(const std::optional<PHLWINDOW> &window, bool next);
ActionResult toggle_container_layout_dispatch(const std::optional<PHLWINDOW> &window);

bool register_layout(void *handle);
void unregister_layout(void *handle);

} // namespace wm
