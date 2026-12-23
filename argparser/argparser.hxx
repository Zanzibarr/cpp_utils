#pragma once

/**
 * @file argparser.hxx
 * @brief CLI argument parser with fluent builder API and optional TOML config overlay.
 * @version 3.3.0
 *
 * @details
 * `ArgParser` parses `argv` into a `ParameterRegistry` (from `parameters.hxx`)
 * so that all argument values are accessible via compile-time names after
 * `parse()` completes.
 *
 * Arguments are registered with a fluent builder:
 * @code
 *   parser.add<"lr", double>().shorthand('l').description("Learning rate")
 *                             .default_val(0.01).require();
 * @endcode
 *
 * Key features:
 *   - Short (`-x`) and long (`--xx`) flag aliases, both optional.
 *   - Auto-generated `--help` / `-h` output with dynamically aligned columns.
 *   - TOML config file overlay: `--config path.toml` loads a TOML file
 *     (built-in minimal parser, no external dependencies) and merges its
 *     values before CLI flags, so CLI always wins.
 *   - `Choices` tables mapping CLI names to enum values, so the `allow()` list
 *     and the string -> enum conversion cannot drift apart.
 *   - Groups of arguments that exist only when another argument has a given value
 *     (`add_group()`): giving or reading an inactive argument is an error.
 *   - Path checks for string arguments: `require_exists()`, `require_parent()`.
 *   - `auto_params` struct generation via `ARGPARSER_STRUCT` macro for
 *     zero-overhead struct-style access.
 *
 * @author Matteo Zanella <matteozanella2@gmail.com>
 * Copyright 2026 Matteo Zanella
 *
 * Repository: https://github.com/Zanzibarr/cpp_utils
 *
 * SPDX-License-Identifier: MIT
 */

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "../parameters/parameters.hxx"  // TODO: Update to the actual path

namespace utilz {
namespace cli {

// Supported value types
using Value = std::variant<int, double, bool, std::string>;

/** Exception thrown when argument parsing fails (unknown flag, type mismatch, etc.). */
struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// ── Enum choices ───────────────────────────────────────────────────────────

/** One entry of a `Choices` table: the CLI name of an enum value. */
template <typename E>
struct ChoiceEntry {
    std::string_view name;
    E value;
};

/**
 * Table mapping CLI names to the values of `E`, built with `make_choices()`.
 * Single source for the allowed names, the string -> enum conversion and its inverse.
 *
 * @code
 *   static constexpr auto MODES = cli::make_choices<Mode>({{"fast", Mode::FAST}, {"exact", Mode::EXACT}});
 *   parser.add<"mode", std::string>().default_val(MODES.name(Mode::FAST)).allow(MODES.names());
 *   Mode mode = MODES.parse(parser.get<"mode", std::string>());
 * @endcode
 *
 * An enum value missing from the table is not detected: it is just not selectable.
 */
template <typename E, std::size_t N>
struct Choices {
    std::array<ChoiceEntry<E>, N> entries;

    /** Names in declaration order, for `Arg::allow()`. */
    [[nodiscard]] constexpr auto names() const -> std::array<std::string_view, N> {
        std::array<std::string_view, N> out{};
        std::ranges::transform(entries, out.begin(), &ChoiceEntry<E>::name);
        return out;
    }

    /** Value called `name`. @throws ParseError if there is none. */
    [[nodiscard]] constexpr auto parse(std::string_view name) const -> E {
        for (const auto& entry : entries) {
            if (entry.name == name) {
                return entry.value;
            }
        }
        throw ParseError(std::format("'{}' is not a valid choice", name));
    }

    /** Name of `value`. @throws std::logic_error if it is not in the table (compile error in constant expressions). */
    [[nodiscard]] constexpr auto name(E value) const -> std::string_view {
        for (const auto& entry : entries) {
            if (entry.value == value) {
                return entry.name;
            }
        }
        throw std::logic_error("Choices::name(): value not in the table");
    }
};

/** Builds a `Choices` table; empty names and duplicate names or values are compile errors. */
template <typename E, std::size_t N>
[[nodiscard]] consteval auto make_choices(const ChoiceEntry<E> (&list)[N]) -> Choices<E, N> {
    for (std::size_t i = 0; i < N; ++i) {
        if (list[i].name.empty()) {
            throw std::logic_error("make_choices(): empty name");
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (list[i].name == list[j].name || list[i].value == list[j].value) {
                throw std::logic_error("make_choices(): duplicate name or value");
            }
        }
    }
    return {std::to_array(list)};
}

// ── Argument descriptor ────────────────────────────────────────────────────

/**
 * Descriptor for a single CLI argument.  Returned by `ArgParser::add<Name, T>()`
 * and configured via the fluent builder methods before `parse()` is called.
 */
struct Arg {
    std::string name;    // long name, e.g. "verbose"
    char shortName = 0;  // short name, e.g. 'v'  (0 = none)
    std::string help{};  // description shown in --help
    bool required = false;

    std::type_index type{typeid(void)};

    std::optional<Value> defaultValue{};
    std::optional<Value> minValue{};                     // inclusive, for int/double
    std::optional<Value> maxValue{};                     // inclusive, for int/double
    std::vector<Value> choices{};                        // allowed values (any type)
    std::function<bool(const Value&)> allowPredicate{};  // optional programmatic allow-check

    std::function<void(const Value&)> setter;   // populates the ParameterRegistry on parse()
    std::function<void(std::string)> unsetter;  // removes the value from the ParameterRegistry (inactive argument)

    bool isPositional = false;  // filled from a bare token rather than from --name

    bool mustExist = false;        // path of an existing regular file
    bool parentMustExist = false;  // path in an existing directory

    std::optional<std::size_t> group{};  // innermost enclosing add_group(), none = always active
    std::string inactiveReason{};        // set by parse(); empty = active

    // ── fluent builders ────────────────────────────────────────────────

    /**
     * Sets the single-character short flag alias.
     * '-h' and '-C' are reserved and will throw.
     */
    auto shorthand(char short_name) -> Arg& {
        if (short_name == 0) {
            throw ParseError("Cannot set 0 as short name");
        }
        if (short_name == 'h') {
            throw ParseError("Short name 'h' is reserved for --help");
        }
        if (short_name == 'C') {
            throw ParseError("Short name 'C' is reserved for --config");
        }
        shortName = short_name;
        return *this;
    }

    auto description(std::string_view desc) -> Arg& {
        help = desc;
        return *this;
    }

    /** The argument must be given (inside `add_group()`: only while the group is active). */
    auto require() -> Arg& {
        required = true;
        return *this;
    }

    /**
     * Path argument: if given, it must name an existing regular file.  The value is stored
     * as an absolute, normalised path.
     *
     * Checked once defaults, config file and command line are merged (so an overridden
     * default is not), and on `set()`.  An empty path means "none" and is accepted,
     * unless the argument is `require()`d.
     * @throws ParseError if the argument type is not `std::string`.
     */
    auto require_exists() -> Arg& {
        check_is_string("require_exists");
        mustExist = true;
        return *this;
    }

    /**
     * Path argument: if given, its parent directory must exist (e.g. output files).
     * Otherwise as `require_exists()`.
     * @throws ParseError if the argument type is not `std::string`.
     */
    auto require_parent() -> Arg& {
        check_is_string("require_parent");
        parentMustExist = true;
        return *this;
    }

    /**
     * Marks the argument as positional: it is filled from a bare token — one that is
     * neither `--name` nor `-x` — instead of from a flag.  Positional arguments are
     * consumed in registration order, and keep their long name for `--help`, for the
     * TOML config file, and for `set()`.
     */
    auto positional(bool on = true) -> Arg& {
        isPositional = on;
        return *this;
    }

    /**
     * Sets the value used when the argument is not given.
     *
     * The value is written through to the `ParameterRegistry` immediately, not only
     * when `parse()` runs, so that a caller who never touches a command line - a
     * library configuring itself through `set()` alone - still reads the declared
     * default rather than an unset parameter.
     */
    template <typename T>
    auto default_val(T value) -> Arg& {
        defaultValue = normalize_and_store(value);
        setter(*defaultValue);
        return *this;
    }

    /**
     * Sets an inclusive lower bound.
     * @throws ParseError if the argument type is not `int` or `double`.
     */
    template <typename T>
    auto min(T value) -> Arg& {
        if (type != typeid(int) && type != typeid(double)) {
            throw ParseError(std::format("min/max constraints only apply to numeric types (--{})", name));
        }
        minValue = normalize_and_store(value);
        return *this;
    }

    /**
     * Sets an inclusive upper bound.
     * @throws ParseError if the argument type is not `int` or `double`.
     */
    template <typename T>
    auto max(T value) -> Arg& {
        if (type != typeid(int) && type != typeid(double)) {
            throw ParseError(std::format("min/max constraints only apply to numeric types (--{})", name));
        }
        maxValue = normalize_and_store(value);
        return *this;
    }

    /**
     * Restricts the argument to a fixed set of values.
     */
    template <typename T>
    auto allow(std::initializer_list<T> list) -> Arg& {
        for (auto val : list) {
            choices.emplace_back(normalize_and_store(val));
        }
        return *this;
    }

    /**
     * Restricts the argument to the values of an existing range (array, vector, span, ...).
     * Values are appended to the choices, like the `initializer_list` overload.
     */
    template <std::ranges::input_range R>
    auto allow(const R& range) -> Arg& {
        for (const auto& val : range) {
            choices.emplace_back(normalize_and_store(val));
        }
        return *this;
    }

    /**
     * Restricts the argument programmatically, with a lambda or any invocable.
     *
     * - Generator, `f()` returning a range of values: evaluated once, now; the
     *   values are appended to the choices (shown in `--help`).
     * - Predicate, `f(T) -> bool` with `T` the argument's type (`int`, `double`,
     *   `bool` or `std::string`): evaluated at every validation; a value is
     *   accepted if it returns true. Not shown in `--help`.
     *
     * Choices and predicate combine (both must accept). Give the predicate an
     * explicitly typed parameter; generic `auto` lambdas must compile for all four types.
     * @throws ParseError if `f` matches neither form for the argument's type.
     */
    template <typename F>
        requires(!std::is_arithmetic_v<std::remove_cvref_t<F>> && std::invocable<F&>)
    auto allow(F&& generator) -> Arg& {
        for (auto&& val : std::invoke(generator)) {
            choices.emplace_back(normalize_and_store(val));
        }
        return *this;
    }

    template <typename F>
        requires(!std::invocable<F&> && !std::ranges::input_range<F>)
    auto allow(F&& predicate) -> Arg& {
        if (type == typeid(int)) {
            set_predicate<int>(std::forward<F>(predicate));
        } else if (type == typeid(double)) {
            set_predicate<double>(std::forward<F>(predicate));
        } else if (type == typeid(bool)) {
            set_predicate<bool>(std::forward<F>(predicate));
        } else {
            set_predicate<std::string>(std::forward<F>(predicate));
        }
        return *this;
    }

   private:
    friend class ArgParser;

    void check_is_string(std::string_view method) const {
        if (type != typeid(std::string)) {
            throw ParseError(std::format("{}() only applies to string arguments (--{})", method, name));
        }
    }

    template <typename T, typename F>
    void set_predicate(F&& predicate) {
        if constexpr (std::is_invocable_r_v<bool, F&, const T&>) {
            allowPredicate = [fn = std::forward<F>(predicate)](const Value& val) mutable {
                return static_cast<bool>(std::invoke(fn, std::get<T>(val)));
            };
        } else {
            throw ParseError(std::format("allow(): callable does not match the type of --{}", name));
        }
    }

    template <typename T>
    auto normalize_and_store(T value) -> Value {
        if constexpr (std::is_same_v<T, bool>) {
            if (type != typeid(bool)) {
                throw ParseError("type mismatch: expected bool");
            }
            return Value{value};
        } else if constexpr (std::is_constructible_v<std::string, T> && !std::is_arithmetic_v<T>) {
            if (type != typeid(std::string)) {
                throw ParseError("type mismatch: expected string");
            }
            return Value{std::string{value}};
        } else if constexpr (std::is_floating_point_v<T>) {
            if (type != typeid(double)) {
                throw ParseError("type mismatch: expected double");
            }
            return Value{static_cast<double>(value)};
        } else if constexpr (std::is_integral_v<T>) {
            if (type == typeid(int)) {
                return Value{static_cast<int>(value)};
            }
            if (type == typeid(double)) {
                return Value{static_cast<double>(value)};  // coerce int literals to double
            }
            throw ParseError("type mismatch: expected int or double");
        } else {
            throw ParseError("unsupported type");
        }
    }
};

// ── Parser ─────────────────────────────────────────────────────────────────

/**
 * CLI argument parser.  Register arguments with `add<Name, T>()`, then call
 * `parse(argc, argv)`.  Parsed values are accessible via `get<Name, T>()` or
 * through the underlying `ParameterRegistry` returned by `parameters()`.
 */
class ArgParser {
   public:
    /**
     * @param programName  Shown in the `--help` usage line.
     * @param description  Optional one-line description shown below the usage line.
     */
    explicit ArgParser(std::string programName, std::string description = "")
        : programName_(std::move(programName)), description_(std::move(description)) {}

    // Each Arg's setter captures `this`: a copied or moved parser would write into the original's registry.
    ArgParser(const ArgParser&) = delete;
    auto operator=(const ArgParser&) -> ArgParser& = delete;
    ArgParser(ArgParser&&) = delete;
    auto operator=(ArgParser&&) -> ArgParser& = delete;
    ~ArgParser() = default;

    /**
     * Registers an argument and returns its descriptor for fluent configuration.
     * The reference stays valid for the parser's lifetime (later `add()` calls do not invalidate it).
     *
     * @tparam Name  Compile-time argument name (also the key in `ParameterRegistry`).
     * @tparam T     CLI value type: `int`, `double`, `bool`, `std::string`.
     * @throws ParseError if a duplicate `Name` is registered.
     */
    template <CTString Name, typename T>
    auto add() -> Arg& {
        const std::string name_str{Name.view()};
        // Linear scan is fine here — registration happens once and n is small.
        for (const auto& existing : args_) {
            if (existing.name == name_str) {
                throw ParseError(std::format("duplicate argument registration: --{}", name_str));
            }
        }

        args_.push_back(Arg{
            .name = name_str,
            .type = typeid(T),
            .setter =
                [this](const Value& val) {
                    if constexpr (std::is_same_v<T, int>) {
                        reg_.set<Name, int>(std::get<int>(val));
                    } else if constexpr (std::is_same_v<T, double>) {
                        reg_.set<Name, double>(std::get<double>(val));
                    } else if constexpr (std::is_same_v<T, bool>) {
                        reg_.set<Name, bool>(std::get<bool>(val));
                    } else if constexpr (std::is_same_v<T, std::string>) {
                        reg_.set<Name, std::string>(std::get<std::string>(val));
                    }
                },
            .unsetter = [this](std::string reason) { reg_.unset<Name>(std::move(reason)); },
            .group = current_group_,
        });

        return args_.back();
    }

    /**
     * Registers arguments that are active only while argument `Key` has one of `values`:
     * every `add()` made by `register_args()` belongs to the group.  Groups nest: an
     * inner group also needs the conditions of the enclosing ones.
     *
     * After `parse()`, an inactive argument has no value, not even its default: `has()`
     * is false, `get()` throws `std::out_of_range` and `set()` throws `ParseError`.
     * Giving it on the command line or in the config file is a `ParseError`; its
     * `require()` and path checks do not apply.  Activity is decided by `parse()`: a later
     * `set()` of `Key` does not change it.
     *
     * @code
     *   parser.add_group<"model">("Cuts", {"b", "c"}, [&] { parser.add<"cut_depth", int>().default_val(0); });
     * @endcode
     *
     * @param title  Heading of the group in `--help`.
     * @throws ParseError if `Key` is not registered yet, or cannot have one of `values`.
     */
    template <CTString Key, typename T, std::invocable F>
    void add_group(std::string_view title, std::initializer_list<T> values, F&& register_args) {
        add_group_impl(Key.view(), title, values, std::forward<F>(register_args));
    }

    /** `add_group()` with a single value, e.g. `true` for a bool `Key`. */
    template <CTString Key, typename T, std::invocable F>
    void add_group(std::string_view title, const T& value, F&& register_args) {
        add_group_impl(Key.view(), title, std::span<const T>(&value, 1), std::forward<F>(register_args));
    }

    /** `add_group()` for a `Key` whose values are the names of `choices`, given as enum values. */
    template <CTString Key, typename E, std::size_t N, std::invocable F>
    void add_group(std::string_view title, const Choices<E, N>& choices, std::initializer_list<E> values, F&& register_args) {
        std::vector<std::string> names;
        for (const E value : values) {
            names.emplace_back(choices.name(value));
        }
        add_group_impl(Key.view(), title, names, std::forward<F>(register_args));
    }

    /**
     * Manually sets a parameter value, bypassing the CLI.
     *
     * Meant for the `parse()` callback (normalising or validating values) or after
     * `parse()`.  Not before it: `parse()` resets every argument to its default or
     * CLI / config value, so an earlier `set()` is lost.
     *
     * @throws ParseError if the parameter is not registered or inactive (`add_group()`), or the value is rejected.
     */
    template <CTString Name, typename T>
    auto set(T value) -> void {
        set_impl(std::string{Name.view()}, value);
    }

    /**
     * Manually sets a parameter value by runtime name, bypassing the CLI.
     *
     * The compile-time overload above exists so that a caller who knows the name at
     * compile time cannot misspell it.  This one is for the callers who do not: a
     * plugin system where the name is assembled at runtime, or a binding layer.  Both
     * go through the same checks, so `min`/`max`/`allow` and the path checks hold either way.
     * Same timing as the overload above: during or after `parse()`, not before.
     *
     * @throws ParseError if the parameter is not registered or inactive (`add_group()`), or the value is rejected.
     */
    template <typename T>
    auto set(std::string_view name, T value) -> void {
        set_impl(std::string{name}, value);
    }

    /**
     * Parses `argv` and populates the `ParameterRegistry`.
     *
     * Precedence (lowest → highest): defaults < TOML config < CLI flags.
     * `--config <file>` is consumed before the second CLI pass and never
     * forwarded to the normal argument matching logic.
     *
     * @throws ParseError on unknown flags, missing required args, inactive args, type errors, etc.
     */
    void parse(int argc, char** argv) { parse_impl(std::span<char*>(argv, static_cast<std::size_t>(argc))); }

    /**
     * Parses `argv` and invokes `callback` with `*this` after a successful parse.
     * Use the callback for cross-argument validation that cannot be expressed
     * per-argument (e.g. mutual exclusion).
     *
     * @throws ParseError on unknown flags, missing required args, type errors, etc.
     */
    template <std::invocable<ArgParser&> Callback>
    void parse(int argc, char** argv, Callback&& callback) {
        parse_impl(std::span<char*>(argv, static_cast<std::size_t>(argc)));
        std::invoke(std::forward<Callback>(callback), *this);
    }

    /**
     * `true` if `--help` / `-h` appears in `argv` as an option, i.e. not as the value of
     * another option (`--name -h`) or of `--config`.  Mirrors the token walk of `parse()`
     * without parsing values, so it can run before (and independently of) it.
     */
    [[nodiscard]] auto help_requested(int argc, char** argv) const -> bool {
        const std::span<char*> argv_span(argv, static_cast<std::size_t>(argc));
        const auto find = [this](auto pred) -> const Arg* {
            const auto iter = std::ranges::find_if(args_, pred);
            return iter == args_.end() ? nullptr : &*iter;
        };
        for (std::size_t i = 1; i < argv_span.size(); ++i) {
            const std::string tok = argv_span[i];
            if (tok == "--help" || tok == "-h") {
                return true;
            }
            if (tok == "--config" || tok == "-C") {
                ++i;  // skip the path
                continue;
            }
            const Arg* arg = nullptr;
            if (tok.starts_with("--")) {
                arg = find([&](const Arg& a) { return a.name == std::string_view(tok).substr(2); });
            } else if (tok.size() == 2 && tok[0] == '-') {
                arg = find([&](const Arg& a) { return a.shortName == tok[1]; });
            }
            if (arg == nullptr) {
                continue;  // positional, negative number or unknown flag: parse() reports the latter
            }
            const bool has_next = i + 1 < argv_span.size();
            if (arg->type != typeid(bool) || (has_next && is_bool_literal(argv_span[i + 1]))) {
                ++i;  // skip the value
            }
        }
        return false;
    }

    // ── accessors ──────────────────────────────────────────────────────

    /** Returns `true` if `Name` was set (from CLI, TOML config, or a default value) and is active. */
    template <CTString Name>
    [[nodiscard]] auto has() const -> bool {
        return reg_.has<Name>();
    }

    /**
     * Returns the parsed value for `Name` as type `T`.
     *
     * @throws std::out_of_range       if `Name` was not parsed or is inactive (`add_group()`).
     * @throws std::bad_variant_access if `T` does not match the stored type.
     */
    template <CTString Name, typename T>
    [[nodiscard]] auto get() const -> std::conditional_t<std::is_same_v<T, std::string>, const T&, T> {
        return reg_.get<Name, T>();
    }

    /** Returns a copy of the `ParameterRegistry` populated by `parse()`. */
    [[nodiscard]] auto parameters() const -> ParameterRegistry { return reg_; }

    /**
     * Returns the `ParameterRegistry` itself, for a caller that reads parameters for as
     * long as the parser is alive and does not want a copy of the slot array per read.
     * `set()` and `parse()` write through it in place; it is valid until the parser is
     * destroyed.
     */
    [[nodiscard]] auto registry() const -> const ParameterRegistry& { return reg_; }

    // ── help ───────────────────────────────────────────────────────────

    /** Prints formatted usage and option descriptions to stdout. */
    void print_help() const { std::cout << help_str(); }

    /** Formatted usage and option descriptions, as printed by `print_help()`. */
    [[nodiscard]] auto help_str() const -> std::string {
        std::ostringstream out;
        const std::size_t col_width = compute_help_col_width();

        auto pad_left = [&](std::string left) -> std::string {
            if (left.size() < col_width) {
                left.resize(col_width, ' ');
            } else {
                left += ' ';
            }
            return left;
        };

        out << "Usage: " << programName_;
        for (const auto& arg : args_) {
            if (arg.required && !arg.isPositional && !arg.group) {
                out << std::format(" --{} <{}>", arg.name, type_to_string(arg.type));
            }
        }
        out << " [options]";
        for (const auto& arg : args_) {
            if (arg.isPositional) {
                out << (arg.required && !arg.group ? std::format(" <{}>", arg.name) : std::format(" [{}]", arg.name));
            }
        }
        out << '\n';
        if (!description_.empty()) {
            out << description_ << "\n";
        }
        out << "\nOptions:\n";
        out << pad_left("  -h, --help") << "Show this help message\n";
        out << pad_left("  -C, --config <file>") << "Load parameters from a TOML config file\n";

        // The arguments of one group (none = those outside any group), below its heading if there are any
        const auto print_args = [&](std::optional<std::size_t> group) {
            bool heading = !group.has_value();  // already printed
            for (const auto& arg : args_) {
                if (arg.group != group) {
                    continue;
                }
                if (!heading) {
                    out << std::format("\n{} (only with {}):\n", groups_[*group].title, group_needs(*group));
                    heading = true;
                }
                std::string left = arg.isPositional ? "  " + arg.name : "  --" + arg.name;
                if (arg.shortName != 0) {
                    left += std::format(", -{}", arg.shortName);
                }
                left += std::format(" <{}>", type_to_string(arg.type));
                out << pad_left(std::move(left)) << arg.help << format_arg_annotations(arg) << '\n';
            }
        };
        print_args(std::nullopt);
        for (std::size_t i = 0; i < groups_.size(); ++i) {
            print_args(i);
        }
        return out.str();
    }

   private:
    // ── groups ─────────────────────────────────────────────────────────

    // Arguments registered by one add_group() call
    struct Group {
        std::string title;
        std::string key;                            // name of the controlling argument
        std::function<bool(const Value&)> accepts;  // active if it accepts the value of `key`
        std::string needs;                          // the condition, for messages: "--key a|b"
        std::optional<std::size_t> parent;          // enclosing group
    };

    template <typename R, typename F>
    void add_group_impl(std::string_view key, std::string_view title, const R& values, F&& register_args) {
        Arg* key_arg = find_arg(std::string{key});
        if (key_arg == nullptr) {
            throw ParseError(std::format("add_group('{}'): --{} is not registered yet", title, key));
        }
        std::vector<Value> accepted;
        std::string needs = display_name(*key_arg) + ' ';
        for (const auto& val : values) {
            Value value = key_arg->normalize_and_store(val);
            validate(*key_arg, value);  // a value `key` can never have is a typo
            needs += (accepted.empty() ? "" : "|") + value_to_string(value);
            accepted.push_back(std::move(value));
        }
        if (accepted.empty()) {
            throw ParseError(std::format("add_group('{}'): no values given for --{}", title, key));
        }
        groups_.push_back({
            .title = std::string{title},
            .key = std::string{key},
            .accepts = [accepted = std::move(accepted)](const Value& val) { return std::ranges::find(accepted, val) != accepted.end(); },
            .needs = std::move(needs),
            .parent = current_group_,
        });

        // Restores the enclosing group even if register_args() throws
        struct Restore {
            std::optional<std::size_t>& current;
            std::optional<std::size_t> previous;
            ~Restore() { current = previous; }
        };
        const Restore restore{.current = current_group_, .previous = current_group_};
        current_group_ = groups_.size() - 1;
        std::invoke(std::forward<F>(register_args));
    }

    /** Every condition of a group, outermost first. */
    [[nodiscard]] auto group_needs(std::size_t idx) const -> std::string {
        const Group& group = groups_[idx];
        return group.parent ? group_needs(*group.parent) + ", " + group.needs : group.needs;
    }

    /** First unmet condition of a group, outermost first; empty if the group is active. */
    [[nodiscard]] auto unmet_condition(std::optional<std::size_t> idx) -> std::string {
        if (!idx) {
            return {};
        }
        const Group& group = groups_[*idx];
        if (auto unmet = unmet_condition(group.parent); !unmet.empty()) {
            return unmet;
        }
        // The key may itself be in a group. No cycles: a key is registered before the groups it controls.
        if (auto unmet = unmet_condition(find_arg(group.key)->group); !unmet.empty()) {
            return unmet;
        }
        const auto value = parsed_.find(group.key);
        return value != parsed_.end() && group.accepts(value->second) ? std::string{} : group.needs;
    }

    /** Rejects the inactive arguments that were given, and drops the value (default) of the others. */
    void resolve_groups() {
        for (auto& arg : args_) {
            const auto unmet = unmet_condition(arg.group);
            arg.inactiveReason = unmet.empty() ? std::string{} : "needs " + unmet;
            if (!unmet.empty() && given_.contains(arg.name)) {
                throw ParseError(std::format("{} {}", display_name(arg), arg.inactiveReason));
            }
        }
        for (const auto& arg : args_) {  // only now: the conditions read parsed_
            if (!arg.inactiveReason.empty()) {
                parsed_.erase(arg.name);
                arg.unsetter("inactive: " + arg.inactiveReason);
            }
        }
    }

    // ── paths ──────────────────────────────────────────────────────────

    /** Makes the value of a path argument absolute and checks it; other arguments are left untouched. */
    static void resolve_path(const Arg& arg, Value& value) {
        if (!arg.mustExist && !arg.parentMustExist) {
            return;
        }
        auto& str = std::get<std::string>(value);
        if (str.empty()) {
            if (arg.required) {
                throw ParseError(std::format("{}: empty path", display_name(arg)));
            }
            return;
        }
        std::error_code err;
        const auto path = std::filesystem::absolute(str).lexically_normal();
        if (arg.mustExist && !std::filesystem::is_regular_file(path, err)) {
            throw ParseError(std::format("{}: file '{}' does not exist", display_name(arg), path.string()));
        }
        if (arg.parentMustExist && !std::filesystem::is_directory(path.parent_path(), err)) {
            throw ParseError(std::format("{}: directory '{}' does not exist", display_name(arg), path.parent_path().string()));
        }
        str = path.string();
    }

    // ── help helpers ──────────────────────────────────────────────────

    static constexpr std::size_t MIN_HELP_COL_WIDTH = 24;

    [[nodiscard]] auto compute_help_col_width() const -> std::size_t {
        std::size_t width = MIN_HELP_COL_WIDTH;
        for (const auto& arg : args_) {
            std::size_t len = 4 + arg.name.size();  // "  --name"
            if (arg.shortName != 0) {
                len += 4;  // ", -x"
            }
            len += 3 + type_to_string(arg.type).size();  // " <type>"
            width = std::max(width, len + 2);
        }
        return width;
    }

    [[nodiscard]] static auto format_arg_annotations(const Arg& arg) -> std::string {
        std::string result;
        if (arg.defaultValue) {
            result += std::format(" [default: {}]", value_to_string(*arg.defaultValue));
        }
        if (arg.minValue && arg.maxValue) {
            result += std::format(" [range: {}..{}]", value_to_string(*arg.minValue), value_to_string(*arg.maxValue));
        }
        if (!arg.choices.empty()) {
            result += " [choices: ";
            for (std::size_t i = 0; i < arg.choices.size(); ++i) {
                if (i != 0U) {
                    result += '|';
                }
                result += value_to_string(arg.choices[i]);
            }
            result += ']';
        }
        if (arg.mustExist) {
            result += " (existing file)";
        }
        if (arg.required) {
            result += " (required)";
        }
        return result;
    }

    // ── lookup index ───────────────────────────────────────────────────
    // Built once at the start of parse_impl(); stable because args_ is not
    // modified after registration ends.

    std::unordered_map<std::string, std::size_t> name_map_;  // name  → index into args_
    std::unordered_map<char, std::size_t> short_map_;        // short → index into args_

    void build_lookup_maps() {
        name_map_.clear();
        short_map_.clear();
        for (std::size_t i = 0; i < args_.size(); ++i) {
            name_map_.emplace(args_[i].name, i);
            if (args_[i].shortName != 0 && !short_map_.emplace(args_[i].shortName, i).second) {
                throw ParseError(std::format("duplicate short name -{} (--{} and --{})", args_[i].shortName,
                                             args_[short_map_.at(args_[i].shortName)].name, args_[i].name));
            }
        }
    }

    template <typename T>
    void set_impl(const std::string& name_str, T value) {
        Arg* arg = find_arg(name_str);
        if (arg == nullptr) {
            throw ParseError(std::format("unknown argument: --{}", name_str));
        }
        if (!arg->inactiveReason.empty()) {
            throw ParseError(std::format("cannot set {}: inactive, {}", display_name(*arg), arg->inactiveReason));
        }
        Value normalized = arg->normalize_and_store(value);
        validate(*arg, normalized);
        resolve_path(*arg, normalized);
        parsed_[name_str] = normalized;
        arg->setter(normalized);
    }

    auto find_arg(const std::string& key) -> Arg* {
        if (!name_map_.empty()) {
            auto name_iter = name_map_.find(key);
            return name_iter != name_map_.end() ? &args_[name_iter->second] : nullptr;
        }
        // Pre-parse fallback used during registration (add() duplicate check, set()).
        for (auto& arg : args_) {
            if (arg.name == key) {
                return &arg;
            }
        }
        return nullptr;
    }

    // The positional argument at `cursor`, advancing it past the one returned. Positionals
    // already given as `--name` are skipped. Null once every positional has been filled.
    auto next_positional_arg(std::size_t& cursor, const std::unordered_set<std::string>& seen) -> Arg* {
        while (cursor < args_.size()) {
            Arg& arg = args_[cursor++];
            if (arg.isPositional && !seen.contains(arg.name)) {
                return &arg;
            }
        }
        return nullptr;
    }

    auto expand_short(char short_ch) -> std::string {
        auto short_iter = short_map_.find(short_ch);
        if (short_iter == short_map_.end()) {
            throw ParseError(std::format("unknown short option: -{}", short_ch));
        }
        return args_[short_iter->second].name;
    }

    // ── CLI parser ─────────────────────────────────────────────────────

    void parse_impl(std::span<char*> argv_span) {
        build_lookup_maps();
        given_.clear();

        // 1. Seed defaults. Validated here rather than in default_val(), since min/max/allow
        //    may be declared after it in the builder chain.
        for (auto& arg : args_) {
            if (arg.defaultValue) {
                validate(arg, *arg.defaultValue);
                parsed_[arg.name] = *arg.defaultValue;
            }
        }

        std::vector<std::string> tokens;
        tokens.reserve(argv_span.size() > 0 ? argv_span.size() - 1 : 0);
        for (std::size_t i = 1; i < argv_span.size(); ++i) {
            tokens.emplace_back(argv_span[i]);
        }

        // 2. First pass: find --config and load TOML (values go into parsed_
        //    but will be overwritten by any CLI flag in the second pass).
        std::vector<std::string> remaining;
        remaining.reserve(tokens.size());
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i] == "--config" || tokens[i] == "-C") {
                if (i + 1 >= tokens.size()) {
                    throw ParseError("--config requires a file path");
                }
                load_toml(tokens[++i]);
            } else {
                remaining.push_back(tokens[i]);
            }
        }

        // 3. Second pass: apply CLI flags (override TOML values)
        parse_cli_arguments(remaining);

        // 4. Reject the inactive arguments that were given, drop the others
        resolve_groups();

        // 5. Check required
        for (const auto& arg : args_) {
            if (arg.required && arg.inactiveReason.empty() && !parsed_.contains(arg.name)) {
                throw ParseError(std::format("required argument missing: {}", display_name(arg)));
            }
        }

        // 6. Check the paths and populate the compile-time ParameterRegistry from all parsed values.
        for (const auto& arg : args_) {
            auto parsed_iter = parsed_.find(arg.name);
            if (parsed_iter != parsed_.end()) {
                resolve_path(arg, parsed_iter->second);
                arg.setter(parsed_iter->second);
            }
        }
    }

    // ── CLI argument processor ─────────────────────────────────────────

    void parse_cli_arguments(const std::vector<std::string>& remaining) {
        std::unordered_set<std::string> seen_cli;
        std::size_t next_positional = 0;
        for (std::size_t i = 0; i < remaining.size(); ++i) {
            const auto& tok = remaining[i];

            if (tok == "--help" || tok == "-h") {
                print_help();
                std::exit(0);
            }

            std::string key;
            if (tok.starts_with("--")) {
                key = tok.substr(2);
            } else if (tok.starts_with("-") && tok.size() == 2 && !is_negative_digit(tok)) {
                key = expand_short(tok[1]);
            } else {
                // A bare token fills the next argument registered as positional. The
                // value is taken from the token itself, so the shared flag path below -
                // which reads the value from the token after it - is not used here.
                Arg* slot = next_positional_arg(next_positional, seen_cli);
                if (slot == nullptr) {
                    throw ParseError(std::format("unexpected token: {}", tok));
                }
                seen_cli.insert(slot->name);
                given_.insert(slot->name);
                parsed_[slot->name] = parse_value(*slot, tok);
                validate(*slot, parsed_[slot->name]);
                continue;
            }

            Arg* arg = find_arg(key);
            if (arg == nullptr) {
                throw ParseError(std::format("unknown argument: --{}", key));
            }

            if (!seen_cli.insert(key).second) {
                throw ParseError(std::format("duplicate CLI argument: --{}", key));
            }

            given_.insert(key);
            process_cli_value(*arg, key, remaining, i);
            validate(*arg, parsed_[key]);
        }
    }

    void process_cli_value(const Arg& arg, const std::string& key, const std::vector<std::string>& remaining, std::size_t& index) {
        // bool flags may be used without a value. The next token is only taken as
        // that value when it actually reads as one: anything else is a token in its
        // own right - the next flag, or a positional argument - and a bare bool flag
        // means true. Without that check `prog --verbose file.txt` would consume the
        // path as the value of --verbose and then report it as an invalid bool.
        if (arg.type == typeid(bool)) {
            if (index + 1 < remaining.size() && is_bool_literal(remaining[index + 1])) {
                parsed_[key] = parse_bool(remaining[++index]);
            } else {
                parsed_[key] = true;
            }
        } else {
            if (index + 1 >= remaining.size()) {
                throw ParseError(std::format("--{} requires a value", key));
            }
            parsed_[key] = parse_value(arg, remaining[++index]);
        }
    }

    // ── TOML loader ────────────────────────────────────────────────────
    //
    // Minimal parser: handles flat key = value pairs and an optional
    // [args] (or any single-level) table header (ignored).  Unknown keys,
    // duplicate keys and lines without '=' throw ParseError.

    void load_toml(const std::string& path) {
        std::ifstream file(path);
        if (!file) {
            throw ParseError(std::format("cannot open config file: {}", path));
        }

        std::unordered_set<std::string> seen_toml;
        std::string line;
        while (std::getline(file, line)) {
            auto stripped = strip_comment(trim(line));
            if (stripped.empty() || stripped[0] == '#' || stripped[0] == '[') {
                continue;
            }

            auto equal = stripped.find('=');
            if (equal == std::string::npos) {
                throw ParseError(std::format("wrongly formatted line in config file: {}", stripped));
            }

            std::string key = trim(stripped.substr(0, equal));
            std::string rawVal = trim(stripped.substr(equal + 1));

            Arg* arg = find_arg(key);
            if (arg == nullptr) {
                throw ParseError(std::format("unknown argument in config file: {}", key));
            }

            if (!seen_toml.insert(key).second) {
                throw ParseError(std::format("duplicate key in config file: {}", key));
            }

            Value toml_value = parse_value(*arg, rawVal);
            validate(*arg, toml_value);
            parsed_[key] = toml_value;
            given_.insert(key);
        }
    }

    // ── string utilities ───────────────────────────────────────────────

    static auto trim(const std::string& str) -> std::string {
        auto begin = str.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos) {
            return {};
        }
        auto end = str.find_last_not_of(" \t\r\n");
        return str.substr(begin, end - begin + 1);
    }

    // Remove everything after the first '#' that is outside a quoted string.
    static auto strip_comment(const std::string& comment) -> std::string {
        bool in_double = false;
        bool in_single = false;
        for (std::size_t i = 0; i < comment.size(); ++i) {
            if (comment[i] == '"' && !in_single) {
                in_double = !in_double;
            }
            if (comment[i] == '\'' && !in_double) {
                in_single = !in_single;
            }
            if (comment[i] == '#' && !in_double && !in_single) {
                return trim(comment.substr(0, i));
            }
        }
        return comment;
    }

    // ── helpers ────────────────────────────────────────────────────────

    /** `--name` for a flag, `<name>` for a positional — how errors refer to `arg`. */
    static auto display_name(const Arg& arg) -> std::string { return arg.isPositional ? std::format("<{}>", arg.name) : "--" + arg.name; }

    /** True for `-N` (single digit) not registered as a short flag: a negative number. */
    auto is_negative_digit(const std::string& tok) const -> bool {
        return std::isdigit(static_cast<unsigned char>(tok[1])) != 0 && !short_map_.contains(tok[1]);
    }

    /** True when `str` is one of the spellings parse_bool() accepts. */
    static auto is_bool_literal(const std::string& str) -> bool {
        return str == "true" || str == "1" || str == "yes" || str == "false" || str == "0" || str == "no";
    }

    static auto parse_bool(const std::string& str) -> bool {
        if (str == "true" || str == "1" || str == "yes") {
            return true;
        }
        if (str == "false" || str == "0" || str == "no") {
            return false;
        }
        throw ParseError(std::format("invalid bool value: {}", str));
    }

    template <typename T>
    static auto convert_to_value(const std::string& raw) -> Value {
        // stoi/stod stop at the first invalid character: reject trailing garbage ("4x", "1.5" for an int).
        const auto require_full = [&raw](std::size_t pos) {
            if (pos != raw.size()) {
                throw ParseError(std::format("'{}' is not a valid number", raw));
            }
        };
        if constexpr (std::is_same_v<T, int>) {
            std::size_t pos = 0;
            const int val = std::stoi(raw, &pos);
            require_full(pos);
            return Value{val};
        } else if constexpr (std::is_same_v<T, bool>) {
            return Value{parse_bool(raw)};
        } else if constexpr (std::is_same_v<T, std::string>) {
            return Value{raw};
        } else if constexpr (std::is_same_v<T, double>) {
            std::size_t pos = 0;
            const double val = std::stod(raw, &pos);
            require_full(pos);
            return Value{val};
        }
        throw ParseError("unsupported type");
    }

    static auto parse_value(const Arg& arg, const std::string& raw) -> Value {
        std::string clean = raw;
        if (clean.size() >= 2) {
            if ((clean.front() == '"' && clean.back() == '"') || (clean.front() == '\'' && clean.back() == '\'')) {
                clean = clean.substr(1, clean.size() - 2);
            }
        }

        try {
            if (arg.type == typeid(int)) {
                return convert_to_value<int>(clean);
            }
            if (arg.type == typeid(bool)) {
                return convert_to_value<bool>(clean);
            }
            if (arg.type == typeid(std::string)) {
                return convert_to_value<std::string>(clean);
            }
            if (arg.type == typeid(double)) {
                return convert_to_value<double>(clean);
            }
        } catch (const std::exception& e) {
            throw ParseError(std::format("invalid value for --{}: {}", arg.name, e.what()));
        }
        throw ParseError("unknown type index");
    }

    static void validate(const Arg& arg, const Value& val) {
        if (!arg.choices.empty()) {
            if (std::ranges::find(arg.choices, val) == arg.choices.end()) {
                throw ParseError(std::format("--{}: value not in allowed choices", arg.name));
            }
        }
        if (arg.allowPredicate && !arg.allowPredicate(val)) {
            throw ParseError(std::format("--{}: value rejected by allow() predicate", arg.name));
        }
        if (std::holds_alternative<int>(val)) {
            int int_val = std::get<int>(val);
            if (arg.minValue && int_val < std::get<int>(*arg.minValue)) {
                throw ParseError(std::format("--{}: value {} below minimum {}", arg.name, int_val, std::get<int>(*arg.minValue)));
            }
            if (arg.maxValue && int_val > std::get<int>(*arg.maxValue)) {
                throw ParseError(std::format("--{}: value {} above maximum {}", arg.name, int_val, std::get<int>(*arg.maxValue)));
            }
        }
        if (std::holds_alternative<double>(val)) {
            double double_val = std::get<double>(val);
            if (std::isnan(double_val) && (arg.minValue || arg.maxValue)) {  // NaN fails no comparison below
                throw ParseError(std::format("--{}: value nan is outside the allowed range", arg.name));
            }
            if (arg.minValue && double_val < std::get<double>(*arg.minValue)) {
                throw ParseError(std::format("--{}: value {} below minimum {}", arg.name, double_val, std::get<double>(*arg.minValue)));
            }
            if (arg.maxValue && double_val > std::get<double>(*arg.maxValue)) {
                throw ParseError(std::format("--{}: value {} above maximum {}", arg.name, double_val, std::get<double>(*arg.maxValue)));
            }
        }
    }

    static auto value_to_string(const Value& value) -> std::string {
        return std::visit(
            [](auto&& val) -> std::string {
                using T = std::decay_t<decltype(val)>;
                if constexpr (std::is_same_v<T, bool>) {
                    return val ? "true" : "false";
                } else if constexpr (std::is_same_v<T, std::string>) {
                    return val;
                } else {
                    return std::format("{}", val);
                }
            },
            value);
    }

    static auto type_to_string(std::type_index type) -> std::string {
        if (type == typeid(int)) {
            return "int";
        }
        if (type == typeid(bool)) {
            return "bool";
        }
        if (type == typeid(std::string)) {
            return "string";
        }
        if (type == typeid(double)) {
            return "double";
        }
        return "unknown";
    }

    std::string programName_;
    std::string description_;
    std::deque<Arg> args_;  // deque: add() hands out references that must survive later add() calls
    std::vector<Group> groups_;
    std::optional<std::size_t> current_group_;  // the one add() registers into
    std::unordered_map<std::string, Value> parsed_;
    std::unordered_set<std::string> given_;  // arguments of the last parse() that came from the command line or the config file
    ParameterRegistry reg_;
};

}  // namespace cli

/**
 * Convenience wrapper: calls `parser.parse()` and returns `true` on success.
 * On `ParseError`, prints the error and the help message, then returns `false`.
 */
inline auto argparser_parse(cli::ArgParser& parser, int argc, char** argv) -> bool {
    try {
        parser.parse(argc, argv);
        return true;
    } catch (const cli::ParseError& e) {
        std::cerr << "Error: " << e.what() << "\n";
        parser.print_help();
        return false;
    }
}

/**
 * Convenience wrapper with a post-parse callback for cross-argument validation.
 * Returns `true` on success; on `ParseError` prints the error and help, returns `false`.
 */
template <std::invocable<cli::ArgParser&> Callback>
inline auto argparser_parse(cli::ArgParser& parser, int argc, char** argv, Callback&& callback) -> bool {
    try {
        parser.parse(argc, argv, std::forward<Callback>(callback));
        return true;
    } catch (const cli::ParseError& e) {
        std::cerr << "Error: " << e.what() << "\n";
        parser.print_help();
        return false;
    }
}

}  // namespace utilz
