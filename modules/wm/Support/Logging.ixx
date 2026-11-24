export module wm.Support.Logging;

import std;
import hyprland.config;
import hyprland.debug;
import hyprland.desktop;
import hyprland.output;
import hyprland.workspace;
import hyprutils.cli;

import wm.Support.ComptimeString;

using std::size_t, std::uint8_t, std::uintptr_t;
using Desktop::View::CWindow;

template <typename T, typename... Types>
concept IsOneOf = (std::same_as<T, Types> || ...);

export namespace wm {

enum class LogLevel : uint8_t {
	TRACE = 0,
	DEBUG,
	WARN,
	ERR,
	CRIT,
};

#ifdef DEBUG_LOGS
template <LogLevel Level, ComptimeString FmtStr, typename... Args>
void log(Args &&...fmt_args)
{
	Log::logger->log(
	    static_cast<Hyprutils::CLI::eLogLevel>(Level),
	    "wm",
	    FmtStr.str,
	    std::forward<Args>(fmt_args)...
	);
}
#else
template <LogLevel Level, ComptimeString FmtStr, typename... Args>
void log(Args &&...)
{}
#endif

} // namespace wm

template <>
struct std::formatter<CWindow *> {
	constexpr auto parse(format_parse_context &ctx) { return ctx.begin(); }

	auto format(const CWindow *thing, format_context &ctx) const
	{
		return std::format_to(
		    ctx.out(),
		    "0x{:x} {{ id: {}, title: {} }}",
		    reinterpret_cast<uintptr_t>(std::to_address(thing)),
		    thing->metadata().initialAppID(),
		    thing->metadata().title()
		);
	}
};

template <>
struct std::formatter<Monitor::CMonitor *> {
	constexpr auto parse(format_parse_context &ctx) { return ctx.begin(); }

	auto format(const Monitor::CMonitor *thing, format_context &ctx) const
	{
		return std::format_to(
		    ctx.out(),
		    "0x{:x} {{ id: {}, name: {} }}",
		    reinterpret_cast<uintptr_t>(std::to_address(thing)),
		    thing->m_id,
		    thing->m_name
		);
	}
};

template <>
struct std::formatter<Workspace::CHLWorkspace *> {
	constexpr auto parse(format_parse_context &ctx) { return ctx.begin(); }

	auto format(const Workspace::CHLWorkspace *thing, format_context &ctx) const
	{
		return std::format_to(
		    ctx.out(),
		    "0x{:x} {{ address: {}, name: {} }}",
		    reinterpret_cast<uintptr_t>(std::to_address(thing)),
		    thing->addressableName(),
		    thing->displayName()
		);
	}
};
