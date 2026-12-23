#pragma once

/**
 * @file software.hxx
 * @brief Interface for a piece of software (with CLI) that needs logging/stats/book-keeping.
 * @version 0.4.0
 *
 * @details
 * `Software` is a toolkit base class: it owns an `ArgParser`, the resulting
 * `ParameterRegistry`, a `Logger` and a `StatsRegistry`, and exposes helpers for
 * CLI configuration, logging, checks, timing, limits, interrupts, RNG and
 * statistics.  It imposes no execution schedule — the derived class calls
 * whatever it needs, whenever it needs it.
 *
 * Parameter names are `CTString` constants collected in a `Params` struct; a
 * derived class extends it with its own names.
 *
 * @code
 *   class Solver : public utilz::Software {
 *      public:
 *       struct Params : Software::Params {
 *           static constexpr utilz::CTString INPUT{"input"};
 *       };
 *
 *       Solver() : Software("solver") { set_version("1.0"); }
 *
 *       auto parse(int argc, char** argv) -> bool {
 *           return Software::parse(
 *               argc, argv, [this] { add_string<Params::INPUT>('i', "instance file").require().require_exists(); });
 *       }
 *
 *       void solve() {
 *           auto t = scoped_timer<"solve">();
 *           while (!should_stop()) { counter_inc<"iterations">(); }
 *       }
 *   };
 *
 *   auto main(int argc, char** argv) -> int {
 *       Solver s;
 *       if (!s.parse(argc, argv)) return 1;
 *       return s.run_guarded([&] { s.solve(); });
 *   }
 * @endcode
 *
 * @author Matteo Zanella <matteozanella2@gmail.com>
 * Copyright 2026 Matteo Zanella
 *
 * Repository: https://github.com/Zanzibarr/cpp_utils
 *
 * SPDX-License-Identifier: MIT
 */

#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <new>
#include <optional>
#include <random>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../argparser/argparser.hxx"
#include "../limits/limits.hxx"
#include "../logger/logger.hxx"
#include "../parameters/parameters.hxx"
#include "../stats_registry/stats_registry.hxx"

namespace utilz {

/**
 * Toolkit base class for CLI software (solvers, experiments, tools).
 *
 * Not meant to be used polymorphically: the destructor is protected and
 * non-virtual, so a `Software*` cannot be deleted directly.
 *
 * Process-wide by nature: time/memory limits (`global_limits`), the SIGINT
 * handler, the stop state and `terminate_flag()`.  Per instance: parser,
 * parameters, logger and stats registry.
 */
class Software {
   public:
    Software(const Software&) = delete;
    auto operator=(const Software&) -> Software& = delete;
    Software(Software&&) = delete;
    auto operator=(Software&&) -> Software& = delete;

    using Clock = std::chrono::steady_clock;

    /** A point in time to poll against; see `Software::deadline()`. */
    class Deadline {
       public:
        explicit Deadline(Clock::time_point end) : end_(end) {}

        [[nodiscard]] auto expired() const -> bool { return Clock::now() >= end_; }

        /** Seconds left (+inf for a deadline that never expires, 0 once expired). */
        [[nodiscard]] auto remaining_s() const -> double {
            if (end_ == Clock::time_point::max()) {
                return std::numeric_limits<double>::infinity();
            }
            return std::max(0.0, std::chrono::duration<double>(end_ - Clock::now()).count());
        }

        [[nodiscard]] auto end() const -> Clock::time_point { return end_; }

       private:
        Clock::time_point end_;
    };

    /**
     * Parameter names, usable wherever a `CTString` name is expected
     * (`add_*<>()`, `arg<>()`, `params().get<>()`).  Extend by inheritance:
     * `struct Params : Software::Params { static constexpr CTString ITERS{"iters"}; };`
     */
    struct Params {
        static constexpr CTString LOG_LEVEL{"log_level"};
        static constexpr CTString LOG_FILE{"log_file"};
        static constexpr CTString TIME_LIMIT{"time_limit"};
        static constexpr CTString MEM_LIMIT{"mem_limit"};
        static constexpr CTString STATS{"stats"};
        static constexpr CTString SEED{"seed"};
        static constexpr CTString THREADS{"threads"};
        static constexpr CTString QUIET{"quiet"};
    };

    /** Common arguments registered by `parse()`; combine with `|` for `exclude_common_args()`. */
    enum class CommonArg : unsigned {
        NONE = 0,
        LOG_LEVEL = 1U << 0,   ///< `--log_level <debug|info|warning|raw|success|error|fatal>`
        LOG_FILE = 1U << 1,    ///< `--log_file <path>`
        TIME_LIMIT = 1U << 2,  ///< `--time_limit <seconds>`
        MEM_LIMIT = 1U << 3,   ///< `--mem_limit <MB>`
        STATS = 1U << 4,       ///< `--stats <bool>`
        SEED = 1U << 5,        ///< `--seed <int>`
        THREADS = 1U << 6,     ///< `--threads <int>`, capped at the core count
        QUIET = 1U << 7,       ///< `--quiet <bool>`: log to the log file only
        ALL = (1U << 8) - 1,
    };

    /** Defaults of the common arguments; change through `common_defaults()` before `parse()`. */
    struct CommonDefaults {
        std::string log_file;   ///< empty = none
        double time_limit = 0;  ///< seconds, 0 = none
        int mem_limit = 0;      ///< MB, 0 = none
        bool stats = false;
        int seed = 0;
        int threads = 1;
        bool quiet = false;
    };

    /** Stats reports printed by `print_reports()`; combine with `|` for `exclude_reports()`. */
    enum class Report : unsigned {
        NONE = 0,
        TIMERS = 1U << 0,
        COUNTERS = 1U << 1,
        GAUGES = 1U << 2,
        HISTOGRAMS = 1U << 3,
        SERIES = 1U << 4,
        ALL = (1U << 5) - 1,
    };

    template <typename E>
        requires std::is_same_v<E, CommonArg> || std::is_same_v<E, Report>
    friend constexpr auto operator|(E a, E b) -> E {
        return static_cast<E>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
    }
    template <typename E>
        requires std::is_same_v<E, CommonArg> || std::is_same_v<E, Report>
    friend constexpr auto operator&(E a, E b) -> E {
        return static_cast<E>(static_cast<unsigned>(a) & static_cast<unsigned>(b));
    }

    /** Why the run is stopping; the first reason wins. */
    enum class StopReason : std::uint8_t { NONE, TIME_LIMIT, MEMORY_LIMIT, INTERRUPT, REQUESTED };

    [[nodiscard]] static constexpr auto to_string(StopReason reason) -> std::string_view {
        constexpr std::array<std::string_view, 5> NAMES{"none", "time limit", "memory limit", "interrupt", "requested"};
        return NAMES[static_cast<std::size_t>(reason)];
    }

    /**
     * Thrown by `stop_point()`.  Catch it where an early stop should unwind to;
     * the reason is in `stop_reason()`.  Not caught specially by `run_guarded()`.
     */
    struct Stopped : std::exception {
        [[nodiscard]] auto what() const noexcept -> const char* override { return "stop requested"; }
    };

    /** Registers the software-specific arguments (through `add_*()` / `parser_`). */
    using RegisterCallback = std::function<void()>;

    /**
     * Cross-argument validation after parsing; reject by throwing `cli::ParseError`.
     * `arg()` / `params()` are readable, values can be normalised with `set_arg()`,
     * and `add_header_line()` / `add_parse_warning()` still reach the header.
     */
    using ValidateCallback = std::function<void()>;

    /**
     * Registers the arguments, parses `argv`, validates, applies the common
     * arguments and logs the header (see `set_header_level()`).
     *
     * The common arguments not excluded by `exclude_common_args()` are registered
     * first; their names are reserved.  Before `validate`, `--threads` is capped at
     * the core count and the directory of `--log_file` is checked.  Common
     * arguments are applied (logger configured, limits armed) only after
     * `validate` succeeds.
     *
     * Call once.  `--help` logs the usage and exits the process.  All output goes
     * through the logger.
     *
     * @param register_args  Registers the software-specific arguments (optional).
     * @param validate       Post-parse validation (optional); a thrown `cli::ParseError`
     *                       is reported like any other parse error.
     * @return `false` on a registration, parse or validation error (the error is
     *         logged, followed by the usage), if the common arguments cannot be
     *         applied (e.g. the log file cannot be opened), or if called a second time.
     */
    [[nodiscard]] auto parse(int argc, char** argv, const RegisterCallback& register_args = {}, const ValidateCallback& validate = {}) -> bool {
        if (parsed_) {
            logger_.error("Software::parse() called twice");
            return false;
        }
        parsed_ = true;

        cmd_line_.clear();
        for (int i = 0; i < argc; ++i) {
            if (i > 0) {
                cmd_line_ += ' ';
            }
            cmd_line_ += argv[i];
        }

        try {
            add_common_args();
            if (register_args) {
                register_args();
            }
        } catch (const std::exception& e) {  // duplicate name, reserved shorthand, too many parameters, ...
            logger_.error() << "argument registration: " << e.what();
            return false;
        }

        // Handled here rather than by the parser, which would print to stdout: same tokens it reacts to
        // (an option value spelled "-h", e.g. `--name -h`, is not a help request)
        if (parser_.help_requested(argc, argv)) {
            logger_.log() << parser_.help_str();
            logger_.flush();
            release_interrupts();
            std::exit(EXIT_SUCCESS);
        }

        try {
            parser_.parse(argc, argv, [&](const cli::ArgParser&) {
                normalize_common_args();
                params_ = parser_.parameters();
                if (validate) {
                    validate();
                }
            });
        } catch (const cli::ParseError& e) {
            logger_.error() << e.what();
            logger_.log() << parser_.help_str();
            return false;
        } catch (const std::exception& e) {  // from `validate` (e.g. a type mismatch in arg<>())
            logger_.error() << "argument validation: " << e.what();
            return false;
        }
        try {
            apply_common_args();
        } catch (const std::exception& e) {  // e.g. the log file cannot be opened
            logger_.error() << e.what();
            return false;
        }
        if (header_enabled_) {
            log_header();
        }
        for (const auto& warning : parse_warnings_) {
            logger_.warning(warning);
        }
        return true;
    }

    /**
     * Runs `fn`, turning any escaping exception into a logged error.
     *
     * @return `fn()`'s result if it returns an integer, `EXIT_SUCCESS` if it returns
     *         `void`; `EXIT_FAILURE` if it throws.
     */
    template <typename F>
    auto run_guarded(F&& fn) -> int {
        try {
            if constexpr (std::is_void_v<std::invoke_result_t<F>>) {
                std::invoke(std::forward<F>(fn));
                return EXIT_SUCCESS;
            } else {
                return static_cast<int>(std::invoke(std::forward<F>(fn)));
            }
        } catch (const std::bad_alloc&) {
            logger_.error("out of memory (std::bad_alloc)");
        } catch (const std::exception& e) {
            logger_.error() << "unhandled exception: " << e.what();
        } catch (...) {
            logger_.error("unhandled non-standard exception");
        }
        logger_.flush();
        return EXIT_FAILURE;
    }

   protected:
    /**
     * @param name         Software name, shown in `--help` and in the header.
     * @param description  One-line description shown in `--help`.
     * @param logger_cfg   Initial logger configuration; its `min_level` is the default
     *                     of `--log_level`.  `async` can only be chosen here.
     * @param start        Reference point for `elapsed_s()` and log timestamps; pass a
     *                     time point captured at the top of `main` to include setup time.
     */
    explicit Software(std::string name, std::string description = "", LoggerConfig logger_cfg = {},
                      std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now())
        : parser_(name, std::move(description)),
          name_(std::move(name)),
          start_(start),
          default_level_(logger_cfg.min_level),
          logger_(std::move(logger_cfg), start) {}

    /// Disarms the limits and the interrupt handler this instance installed: their callbacks capture `this`.
    ~Software() {
        cancel_time_limit();
        cancel_memory_limit();
        release_interrupts();
        logger_.flush();
    }

    // ── CLI ────────────────────────────────────────────────────────────

    /**
     * Excludes common arguments from `parse()` (cumulative); their names become free
     * for the derived class.  Must be called before `parse()`.
     */
    void exclude_common_args(CommonArg args) {
        if (parsed_) {
            logger_.error("Software::exclude_common_args() called after parse()");
            return;
        }
        excluded_ = excluded_ | args;
    }

    /** `true` if `arg` is registered by `parse()`, i.e. not excluded. */
    [[nodiscard]] auto has_common_arg(CommonArg arg) const -> bool { return (excluded_ & arg) == CommonArg::NONE; }

    /** Defaults of the common arguments, editable before `parse()`. */
    [[nodiscard]] auto common_defaults() -> CommonDefaults& { return common_defaults_; }

    /**
     * Registers `--Name` of type `T` and returns it for further chaining
     * (`.default_val()`, `.min()`, `.require()`, ...).
     *
     * @param short_name  Shorthand `-x` (0 = none).
     * @throws cli::ParseError on a duplicate name or reserved shorthand.
     */
    template <CTString Name, typename T>
    auto add_arg(char short_name, std::string_view desc) -> cli::Arg& {
        auto& a = parser_.add<Name, T>().description(desc);
        if (short_name != 0) {
            a.shorthand(short_name);
        }
        return a;
    }

    template <CTString Name, typename T>
    auto add_arg(std::string_view desc) -> cli::Arg& {
        return add_arg<Name, T>(0, desc);
    }

    template <CTString Name, typename... Args>
    auto add_int(Args&&... args) -> cli::Arg& {
        return add_arg<Name, int>(std::forward<Args>(args)...);
    }
    template <CTString Name, typename... Args>
    auto add_double(Args&&... args) -> cli::Arg& {
        return add_arg<Name, double>(std::forward<Args>(args)...);
    }
    template <CTString Name, typename... Args>
    auto add_bool(Args&&... args) -> cli::Arg& {
        return add_arg<Name, bool>(std::forward<Args>(args)...);
    }
    template <CTString Name, typename... Args>
    auto add_string(Args&&... args) -> cli::Arg& {
        return add_arg<Name, std::string>(std::forward<Args>(args)...);
    }

    /**
     * Registers the string argument `--Name`, restricted to the names of `choices`
     * and defaulting to `def`.  Read it back as an enum with `arg_choice()`.
     *
     * @param choices  Table built with `cli::make_choices()`.
     * @throws std::logic_error if `def` is not in `choices`.
     */
    template <CTString Name, typename E, std::size_t N>
    auto add_choice(std::string_view desc, const cli::Choices<E, N>& choices, E def) -> cli::Arg& {
        return add_string<Name>(desc).default_val(choices.name(def)).allow(choices.names());
    }

    /**
     * Registers arguments that are active only while `--Key` (registered before) has one
     * of `values`: those added by `register_args()`, which may nest further groups.
     * Giving an inactive argument is a parse error, reading it with `arg()` throws
     * `std::out_of_range`.  See `cli::ArgParser::add_group()`.
     *
     * @param title  Heading of the group in `--help`.
     */
    template <CTString Key, typename T, std::invocable F>
    void add_group(std::string_view title, std::initializer_list<T> values, F&& register_args) {
        parser_.add_group<Key>(title, values, std::forward<F>(register_args));
    }

    /** `add_group()` with a single value, e.g. `true` for a bool `Key`. */
    template <CTString Key, typename T, std::invocable F>
    void add_group(std::string_view title, const T& value, F&& register_args) {
        parser_.add_group<Key>(title, value, std::forward<F>(register_args));
    }

    /** `add_group()` for a `Key` registered with `add_choice()`; pass the same `choices`. */
    template <CTString Key, typename E, std::size_t N, std::invocable F>
    void add_group(std::string_view title, const cli::Choices<E, N>& choices, std::initializer_list<E> values, F&& register_args) {
        parser_.add_group<Key>(title, choices, values, std::forward<F>(register_args));
    }

    /** Parsed parameters (empty before `parse()`); read-only snapshot of the parser's result. */
    [[nodiscard]] auto params() const -> const ParameterRegistry& { return params_; }

    /** Shorthand for `params().get<Name, T>()`; throws `std::out_of_range` if `Name` is inactive (`add_group()`). */
    template <CTString Name, typename T>
    [[nodiscard]] auto arg() const -> decltype(auto) {
        return params_.get<Name, T>();
    }

    /** Enum value of an argument registered with `add_choice()`; pass the same `choices`. */
    template <CTString Name, typename E, std::size_t N>
    [[nodiscard]] auto arg_choice(const cli::Choices<E, N>& choices) const -> E {
        return choices.parse(arg<Name, std::string>());
    }

    /**
     * Overrides a parsed value (e.g. normalisation inside `validate`), keeping
     * `params()` in sync.  `min` / `max` / `allow` and the path checks still apply.
     *
     * @throws cli::ParseError if `Name` is not registered or inactive, or the value is rejected.
     */
    template <CTString Name, typename T>
    void set_arg(T value) {
        parser_.set<Name>(std::move(value));
        params_ = parser_.parameters();
    }

    /** Collects a warning, logged right after the header; for use during `parse()` (e.g. from `validate`). */
    void add_parse_warning(std::string warning) { parse_warnings_.push_back(std::move(warning)); }

    /**
     * For `validate`: rewrites string parameter `--Name` as an absolute, lexically
     * normalised path (relative paths resolve against the current directory).
     * Empty values are left untouched.
     *
     * @throws cli::ParseError if `Name` is not registered.
     */
    template <CTString Name>
    void make_absolute() {
        const auto& path = arg<Name, std::string>();
        if (path.empty()) {
            return;
        }
        set_arg<Name>(std::filesystem::absolute(path).lexically_normal().string());
    }

    /** For `validate`: throws a `cli::ParseError` unless `--Name` names an existing regular file. */
    template <CTString Name>
    void require_file() const {
        const auto& path = arg<Name, std::string>();
        std::error_code err;
        if (!std::filesystem::is_regular_file(path, err)) {
            throw cli::ParseError(std::format("--{}: file '{}' does not exist", Name.view(), path));
        }
    }

    /** For `validate`: throws a `cli::ParseError` unless the directory of `--Name` exists (empty path = ok). */
    template <CTString Name>
    void require_parent_dir() const {
        check_parent_dir(Name.view(), arg<Name, std::string>());
    }

    // ── files ──────────────────────────────────────────────────────────

    /**
     * Opens `path` for reading (default mode `std::ios::in`).  Logs FATAL (and aborts)
     * if the file does not exist, is not a regular file, or cannot be opened.
     */
    [[nodiscard]] auto open_input(const std::string& path, std::ios::openmode mode = std::ios::in) -> std::ifstream {
        return open_stream<std::ifstream>(path, mode | std::ios::in, "reading");
    }

    /** `open_input(--Name)`: opens the file named by a string parameter. */
    template <CTString Name>
    [[nodiscard]] auto open_input(std::ios::openmode mode = std::ios::in) -> std::ifstream {
        return open_input(arg<Name, std::string>(), mode);
    }

    /** Opens `path` for writing (default mode `std::ios::out`).  Logs FATAL (and aborts) on any error. */
    [[nodiscard]] auto open_output(const std::string& path, std::ios::openmode mode = std::ios::out) -> std::ofstream {
        return open_stream<std::ofstream>(path, mode | std::ios::out, "writing");
    }

    /** `open_output(--Name)`: opens the file named by a string parameter. */
    template <CTString Name>
    [[nodiscard]] auto open_output(std::ios::openmode mode = std::ios::out) -> std::ofstream {
        return open_output(arg<Name, std::string>(), mode);
    }

    // ── logging ────────────────────────────────────────────────────────
    //
    // Each helper returns a stream at that level.  Below the logger's minimum
    // level the stream is inactive and `<<` formats nothing — but the operands
    // themselves are still evaluated.  While a box is open (`open_box()`), each
    // line of a message is framed as "| text |".

    /**
     * A `Logger::log_stream` that frames its message while a box is open.
     * Buffers only then (and only if the level passes); otherwise `<<` goes straight to the logger.
     */
    class LogStream {
       public:
        LogStream(Logger::log_stream inner, int box_width) : inner_(std::move(inner)) {
            if (box_width > 0 && inner_.active()) {
                width_ = box_width;
                buf_.emplace();
            }
        }
        LogStream(const LogStream&) = delete;
        auto operator=(const LogStream&) -> LogStream& = delete;
        LogStream(LogStream&&) = delete;
        auto operator=(LogStream&&) -> LogStream& = delete;

        template <typename T>
        auto operator<<(const T& val) -> LogStream& {
            if (buf_) {
                *buf_ << val;
            } else {
                inner_ << val;
            }
            return *this;
        }

        ~LogStream() {
            if (buf_) {
                inner_ << frame(buf_->view(), width_);  // inner_ flushes (and, if FATAL, aborts) after this body
            }
        }

       private:
        static auto frame(std::string_view text, int width) -> std::string {
            std::string out;
            for (std::size_t pos = 0;;) {
                const auto end = text.find('\n', pos);
                out += std::format("| {:<{}} |", text.substr(pos, end - pos), width);
                if (end == std::string_view::npos) {
                    return out;
                }
                out += '\n';
                pos = end + 1;
            }
        }

        Logger::log_stream inner_;
        std::optional<std::ostringstream> buf_;
        int width_ = 0;
    };

    /** Closes its box when destroyed, also on an exception (e.g. `Stopped`).  See `open_box()`. */
    class BoxScope {
       public:
        BoxScope(const BoxScope&) = delete;
        auto operator=(const BoxScope&) -> BoxScope& = delete;
        BoxScope(BoxScope&&) = delete;
        auto operator=(BoxScope&&) -> BoxScope& = delete;
        ~BoxScope() {
            sw_.box_width_.store(0, std::memory_order_relaxed);
            sw_.logger_.info() << std::format("+{}+", std::string(width_ + 2, '-'));
        }

       private:
        friend class Software;
        BoxScope(Software& sw, std::string_view title, int width) : sw_(sw), width_(width) {
            const std::string t = title.empty() ? std::string{} : std::format(" {} ", title);
            const int dashes = std::max(width + 2 - static_cast<int>(t.size()), 0);
            sw_.logger_.info() << std::format("+{}{}{}+", std::string(dashes / 2, '-'), t, std::string(dashes - (dashes / 2), '-'));
            sw_.box_width_.store(width, std::memory_order_relaxed);
        }
        Software& sw_;
        int width_;
    };

    static constexpr int DEFAULT_BOX_WIDTH = 70;

    /**
     * Opens a box: logs a top border with `title` (INFO) and, until the returned scope is destroyed,
     * frames every line logged through this class — by the derived class or by `Software` itself (limit
     * warnings, check failures, reports) — as "| text |", padded to `width` characters.  The scope's
     * destructor logs the bottom border (INFO).  Longer lines overflow the right border; width counts
     * bytes, so non-ASCII text misaligns it.
     * @throws std::logic_error if a box is already open (no nesting).
     */
    [[nodiscard]] auto open_box(std::string_view title, int width = DEFAULT_BOX_WIDTH) -> BoxScope {
        if (box_width_.load(std::memory_order_relaxed) > 0) {
            throw std::logic_error("Software::open_box(): a box is already open");
        }
        return {*this, title, std::max(width, 1)};
    }

    /** Full control over the logger (`set_config()`, `set_min_level()`, `open_file()`, ...); it bypasses boxes. */
    [[nodiscard]] auto logger() -> Logger& { return logger_; }

    [[nodiscard]] auto log() -> LogStream { return log_at(LoggerLevel::RAW); }  ///< RAW level
    [[nodiscard]] auto log_debug() -> LogStream { return log_at(LoggerLevel::DEBUG); }
    [[nodiscard]] auto log_info() -> LogStream { return log_at(LoggerLevel::INFO); }
    [[nodiscard]] auto log_warning() -> LogStream { return log_at(LoggerLevel::WARNING); }
    [[nodiscard]] auto log_success() -> LogStream { return log_at(LoggerLevel::SUCCESS); }
    [[nodiscard]] auto log_error() -> LogStream { return log_at(LoggerLevel::ERROR); }
    /// @warning Aborts the process once the message is flushed.
    [[nodiscard]] auto log_fatal() -> LogStream { return log_at(LoggerLevel::FATAL); }
    [[nodiscard]] auto log_at(LoggerLevel lvl) -> LogStream { return {logger_[lvl], box_width_.load(std::memory_order_relaxed)}; }

    /** Version string shown in the header. */
    void set_version(std::string version) { version_ = std::move(version); }

    /**
     * Build provenance shown on the `build:` header line, e.g. from a build system:
     * `build: <build_time> (debug) | git <git_hash>`.  Either may be empty; without a
     * `build_time` the compile time of this header's translation unit is shown.
     */
    void set_build_info(std::string git_hash, std::string build_time = "") {
        git_hash_ = std::move(git_hash);
        build_time_ = std::move(build_time);
    }

    /** Level the header is logged at (default `INFO`): it shows only if that level passes the filter. */
    void set_header_level(LoggerLevel lvl) { header_level_ = lvl; }

    /** Enables or disables the header logged by `parse()` (default enabled). */
    void enable_header(bool enabled = true) { header_enabled_ = enabled; }

    /** Enables or disables the parsed-parameters table at the end of the header (default enabled). */
    void enable_header_params(bool enabled = true) { header_params_ = enabled; }

    /** Appends a custom line to the header; call before or during `parse()` (e.g. from `validate`). */
    void add_header_line(std::string line) { header_lines_.push_back(std::move(line)); }

    // ── checks ─────────────────────────────────────────────────────────

    /** Logs a FATAL "check failed" with the caller's location (and aborts) unless `condition` holds. */
    void check(bool condition, std::string_view message, std::source_location loc = std::source_location::current()) {
        if (!condition) [[unlikely]] {
            log_fatal() << std::format("check failed in {} ({}:{}): {}", loc.function_name(), loc.file_name(), loc.line(), message);
        }
    }

    /**
     * Like `check()`, compiled out with `NDEBUG`.  Pass a callable returning `bool`
     * for an expensive condition: it is not even evaluated in release builds.
     */
    template <typename Cond>
    void debug_check([[maybe_unused]] Cond&& condition, [[maybe_unused]] std::string_view message,
                     [[maybe_unused]] std::source_location loc = std::source_location::current()) {
#ifndef NDEBUG
        if constexpr (std::is_invocable_r_v<bool, Cond>) {
            check(std::invoke(std::forward<Cond>(condition)), message, loc);
        } else {
            check(static_cast<bool>(condition), message, loc);
        }
#endif
    }

    // ── time ───────────────────────────────────────────────────────────

    /** Seconds elapsed since the `start` time point given to the constructor. */
    [[nodiscard]] auto elapsed_s() const -> double { return std::chrono::duration<double>(Clock::now() - start_).count(); }

    /**
     * Arms the process-wide time limit as a total budget counted from `start`
     * (the same clock as `elapsed_s()`), replacing any previous one and clearing
     * `time_up()`.  Fires immediately if the budget is already spent.
     * `--time_limit` calls this after parsing.
     */
    void set_time_limit(std::chrono::duration<double> budget) {
        cancel_time_limit();
        global_limits::time_flag.store(false, std::memory_order_release);
        clear_stop(StopReason::TIME_LIMIT);
        time_end_ = saturating_add(start_, budget);
        if (time_end_ == Clock::time_point::max()) {
            return;  // budget beyond the clock's range (e.g. +inf): no limit
        }
        owns_time_limit_ = true;
        const auto on_expire = [this] {
            global_limits::time_flag.store(true, std::memory_order_release);
            raise_stop(StopReason::TIME_LIMIT);
            log_warning() << "time limit reached (" << time_limit_s() << " s)";
        };
        if (const auto remaining = time_end_ - Clock::now(); remaining > Clock::duration::zero()) {
            global_limits::global_time_limiter.set(remaining, on_expire);
        } else {
            on_expire();
        }
    }

    /** Disarms the time limit armed by this instance; `time_up()` keeps its value. */
    void cancel_time_limit() {
        if (owns_time_limit_) {
            global_limits::global_time_limiter.cancel();
            owns_time_limit_ = false;
        }
        time_end_ = Clock::time_point::max();
    }

    /** Configured budget in seconds (0 = no limit). */
    [[nodiscard]] auto time_limit_s() const -> double {
        return time_end_ == Clock::time_point::max() ? 0.0 : std::chrono::duration<double>(time_end_ - start_).count();
    }

    /** Seconds left before the time limit (+inf without a limit, 0 once spent); e.g. for an external solver's own limit. */
    [[nodiscard]] auto time_left_s() const -> double {
        if (time_end_ == Clock::time_point::max()) {
            return std::numeric_limits<double>::infinity();
        }
        return std::max(0.0, std::chrono::duration<double>(time_end_ - Clock::now()).count());
    }

    /** `true` once the global time limit fired (~1 ns relaxed load, fine in hot loops). */
    [[nodiscard]] static auto time_up() -> bool { return global_limits::time_reached(); }

    /**
     * Local deadline `duration` from now, capped at the global time limit, so a
     * phase budget never outlives the total one.  Polling it reads the clock
     * (~20 ns); prefer `should_stop()` in the tightest loops.
     */
    [[nodiscard]] auto deadline(std::chrono::duration<double> duration) const -> Deadline {
        return Deadline(std::min(saturating_add(Clock::now(), duration), time_end_));
    }

    /** Deadline at the global time limit (never expires without one). */
    [[nodiscard]] auto deadline() const -> Deadline { return Deadline(time_end_); }

    // ── memory ─────────────────────────────────────────────────────────

    /** Current process RSS in MB (0 if sampling fails). */
    [[nodiscard]] static auto memory_mb() -> std::size_t { return memlim::current_memory_bytes() / memlim::BYTES_PER_MB; }

    /**
     * Arms the process-wide RSS limit, replacing any previous one and clearing
     * `memory_up()`.  `--mem_limit` calls this after parsing.
     */
    void set_memory_limit(std::size_t limit_mb) {
        cancel_memory_limit();
        global_limits::memory_flag.store(false, std::memory_order_release);
        clear_stop(StopReason::MEMORY_LIMIT);
        memory_limit_mb_ = limit_mb;
        owns_memory_limit_ = true;
        ::utilz::set_memory_limit(limit_mb, [this] {
            raise_stop(StopReason::MEMORY_LIMIT);
            log_warning() << "memory limit reached (" << memory_limit_mb_ << " MB)";
        });
    }

    /** Disarms the memory limit armed by this instance; `memory_up()` keeps its value. */
    void cancel_memory_limit() {
        if (owns_memory_limit_) {
            ::utilz::cancel_memory_limit();
            owns_memory_limit_ = false;
        }
        memory_limit_mb_ = 0;
    }

    /** Configured RSS limit in MB (0 = no limit). */
    [[nodiscard]] auto memory_limit_mb() const -> std::size_t { return memory_limit_mb_; }

    /** `true` once the global memory limit fired. */
    [[nodiscard]] static auto memory_up() -> bool { return global_limits::memory_reached(); }

    // ── stopping ───────────────────────────────────────────────────────

    /**
     * Installs a SIGINT handler: the first Ctrl+C requests a cooperative stop
     * (`StopReason::INTERRUPT`), a second one exits immediately (status 130).
     * Restored on destruction.
     *
     * @param hide_echo  Hide the `^C` echoed by the terminal (if stdin is a terminal).
     */
    void handle_interrupts(bool hide_echo = true) {
        if (owns_interrupts_) {
            return;
        }
        struct sigaction action{};
        action.sa_handler = on_sigint;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, &old_sigint_);
        owns_interrupts_ = true;

        if (hide_echo && isatty(STDIN_FILENO) == 1 && tcgetattr(STDIN_FILENO, &old_termios_) == 0) {
            termios term = old_termios_;
            term.c_lflag &= ~static_cast<tcflag_t>(ECHOCTL);
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &term);
            termios_saved_ = true;
        }
    }

    /** `true` once Ctrl+C was pressed (after `handle_interrupts()`). */
    [[nodiscard]] static auto interrupted() -> bool { return interrupt_flag_.load(std::memory_order_relaxed); }

    /** Requests a cooperative stop from code (e.g. optimality proven); `should_stop()` turns true. */
    static void request_stop() { raise_stop(StopReason::REQUESTED); }

    /** First reason a stop was raised (`NONE` while running). */
    [[nodiscard]] static auto stop_reason() -> StopReason { return stop_reason_.load(std::memory_order_acquire); }

    /** Any stop source fired: time or memory limit, interrupt, `request_stop()`.  A few relaxed loads. */
    [[nodiscard]] static auto should_stop() -> bool {
        return stop_reason_.load(std::memory_order_relaxed) != StopReason::NONE || time_up() || memory_up();
    }

    /**
     * Throws `Stopped` if `should_stop()`: a check point for long phases that can
     * be abandoned (model building, preprocessing).  Never call it from code that
     * cannot propagate exceptions (signal handlers, C callbacks).
     */
    static void stop_point() {
        if (should_stop()) [[unlikely]] {
            throw Stopped{};
        }
    }

    /**
     * Plain flag set to 1 by every stop source, for external code that polls a
     * `volatile int*` (e.g. `CPXsetterminate(env, terminate_flag())`).
     */
    [[nodiscard]] static auto terminate_flag() -> volatile std::sig_atomic_t* { return &terminate_flag_; }

    // ── random numbers ─────────────────────────────────────────────────
    //
    // One generator per thread, seeded from `seed()` and a logical worker index,
    // so a thread's stream depends on its role, not on scheduling.

    /** Seed of the run: `--seed`, or `set_seed()`. */
    [[nodiscard]] auto seed() const -> std::uint64_t { return seed_; }

    /** Overrides the seed; affects generators seeded afterwards. */
    void set_seed(std::uint64_t seed) { seed_ = seed; }

    /** Seeds the calling thread's generator for worker `index`; call once at worker startup. */
    void seed_rng(std::uint64_t index) {
        auto& state = rng_state();
        state.gen.seed(splitmix64(seed_ ^ (index + 1)));
        state.ready = true;
    }

    /** The calling thread's generator (seeded as worker 0 if `seed_rng()` was never called). */
    [[nodiscard]] auto rng() -> std::mt19937_64& {
        auto& state = rng_state();
        if (!state.ready) {
            seed_rng(0);
        }
        return state.gen;
    }

    /** SplitMix64 finaliser: maps close inputs (seed, index) to uncorrelated 64-bit values. */
    [[nodiscard]] static constexpr auto splitmix64(std::uint64_t state) -> std::uint64_t {
        state += 0x9E3779B97F4A7C15ULL;
        state = (state ^ (state >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        state = (state ^ (state >> 27U)) * 0x94D049BB133111EBULL;
        return state ^ (state >> 31U);
    }

    // ── threads ────────────────────────────────────────────────────────

    /** Thread budget: `--threads` (capped at the core count), or `common_defaults().threads`. */
    [[nodiscard]] auto threads() const -> int { return threads_; }

    // ── timers ─────────────────────────────────────────────────────────
    //
    // Named timers live in `stats()` (per thread, lock-free on the hot path) and
    // appear in the timer report; each start→stop is one recorded sample.

    /** RAII timer: starts now, records on scope exit.  `auto t = scoped_timer<"phase">();` */
    template <CTString Name>
    [[nodiscard]] auto scoped_timer() {
        return make_scoped_timer<Name>(stats_);
    }

    template <CTString Name>
    void timer_start() {
        stats_.start<Name>();
    }

    /** Stops `Name` and records the sample; no-op if not running. */
    template <CTString Name>
    void timer_stop() {
        stats_.stop<Name>();
    }

    template <CTString Name>
    [[nodiscard]] auto timer_running() const -> bool {
        return stats_.is_running<Name>();
    }

    /** Accumulated time of `Name` on this thread in unit `D` (default seconds), including the running lap. */
    template <CTString Name, timer_detail::ValidDuration D = std::chrono::seconds>
    [[nodiscard]] auto timer_elapsed() const -> double {
        return stats_.elapsed<Name, D>();
    }

    /** Sample statistics of `Name` on this thread (count, mean, min, max, ...; in ns). */
    template <CTString Name>
    [[nodiscard]] auto timer_stats() const -> TimerStats {
        return stats_.stats<Name>();
    }

    /** Clears `Name` on all threads. */
    template <CTString Name>
    void timer_reset() {
        stats_.reset<Name>();
    }

    // ── counters (atomic, lock-free) ───────────────────────────────────

    template <CTString Name>
    void counter_inc(int64_t delta = 1) {
        stats_.counter_inc<Name>(delta);
    }
    template <CTString Name>
    void counter_dec(int64_t delta = 1) {
        stats_.counter_dec<Name>(delta);
    }
    template <CTString Name>
    void counter_set(int64_t value) {
        stats_.counter_set<Name>(value);
    }
    template <CTString Name>
    [[nodiscard]] auto counter_get() -> int64_t {
        return stats_.counter_get<Name>();
    }
    /** Cached atomic for the hottest loops: no lookup per increment. */
    template <CTString Name>
    [[nodiscard]] auto counter_ref() -> std::atomic<int64_t>* {
        return stats_.counter_ref<Name>();
    }
    template <CTString Name>
    void counter_reset() {
        stats_.counter_reset<Name>();
    }

    // ── gauges (count / mean / min / max / stddev of recorded values) ──

    template <CTString Name>
    void gauge_record(double value) {
        stats_.gauge_record<Name>(value);
    }
    template <CTString Name>
    [[nodiscard]] auto gauge_get() {
        return stats_.gauge_get<Name>();
    }
    template <CTString Name>
    void gauge_reset() {
        stats_.gauge_reset<Name>();
    }

    // ── histograms (equal-width buckets + underflow / overflow) ────────

    /** Fixes the bounds of `Name`; call before recording, or the histogram defaults to [0, 1). */
    template <CTString Name>
    void histogram_create(double low, double high, std::size_t n_buckets = StatsRegistry::DEFAULT_HISTOGRAM_BUCKETS) {
        stats_.histogram_create<Name>(low, high, n_buckets);
    }
    template <CTString Name>
    void histogram_record(double value) {
        stats_.histogram_record<Name>(value);
    }
    template <CTString Name>
    [[nodiscard]] auto histogram_get() {
        return stats_.histogram_get<Name>();
    }
    template <CTString Name>
    void histogram_reset() {
        stats_.histogram_reset<Name>();
    }

    // ── series (timestamped history, e.g. incumbent / bound over time) ─

    /** Pre-reserves `capacity` points per thread, avoiding reallocations on the hot path. */
    template <CTString Name>
    void series_create(std::size_t capacity = StatsRegistry::DEFAULT_SERIES_CAPACITY) {
        stats_.series_create<Name>(capacity);
    }
    /** Appends `{now, value}`; lock-free after the first push per thread. */
    template <CTString Name>
    void series_push(double value) {
        stats_.series_push<Name>(value);
    }
    /** All points, sorted by time; do not call concurrently with `series_push<Name>()`. */
    template <CTString Name>
    [[nodiscard]] auto series_get() const {
        return stats_.series_get<Name>();
    }
    /** Like `series_get()`, as `{seconds since start, value}` on the `elapsed_s()` clock. */
    template <CTString Name>
    [[nodiscard]] auto series_get_rel() const -> std::vector<std::pair<double, double>> {
        const auto points = stats_.series_get<Name>();
        const auto origin = std::chrono::duration<double>(start_.time_since_epoch()).count();
        std::vector<std::pair<double, double>> result;
        result.reserve(points.size());
        for (const auto& p : points) {
            result.emplace_back((static_cast<double>(p.timestamp_ns) * 1e-9) - origin, p.value);
        }
        return result;
    }
    template <CTString Name>
    void series_reset() {
        stats_.series_reset<Name>();
    }
    /** Time origin of `Name` in reports (default now), e.g. the start of a solve; see `StatsRegistry::series_set_origin()`. */
    template <CTString Name>
    void series_set_origin(Clock::time_point origin = Clock::now()) {
        stats_.series_set_origin<Name>(origin);
    }
    template <CTString Name>
    void series_clear_origin() {
        stats_.series_clear_origin<Name>();
    }

   public:
    // ── reports ────────────────────────────────────────────────────────

    /** Direct access to the registry, for anything the helpers above do not cover. */
    [[nodiscard]] auto stats() -> StatsRegistry& { return stats_; }
    [[nodiscard]] auto stats() const -> const StatsRegistry& { return stats_; }

    /** `true` if `--stats` was passed (always `false` if `CommonArg::STATS` is excluded). */
    [[nodiscard]] auto stats_requested() const -> bool { return stats_requested_; }

    /** Excludes reports from `print_reports()` (cumulative; default: print all). */
    void exclude_reports(Report reports) { excluded_reports_ = excluded_reports_ | reports; }

    /** `true` if `report` is printed by `print_reports()`, i.e. not excluded. */
    [[nodiscard]] auto has_report(Report report) const -> bool { return (excluded_reports_ & report) == Report::NONE; }

    /**
     * Logs the reports not excluded by `exclude_reports()`, at RAW level (console
     * and log file; filtered out at `--log_level success` and above).
     */
    void print_reports() { print_reports(static_cast<Report>(static_cast<unsigned>(Report::ALL) & ~static_cast<unsigned>(excluded_reports_))); }

    /** Points shown per series by `print_reports()` (default 10; the last point is always shown). */
    void set_series_preview(std::size_t points) { series_preview_ = points; }

    /** Logs exactly `reports`, ignoring `exclude_reports()`. */
    void print_reports(Report reports) {
        const auto wanted = [&](Report r) { return (reports & r) != Report::NONE; };
        std::string text;
        const auto section = [&](std::string_view title, const std::string& body) {  // same 52-column box as StatsRegistry
            if (body.empty()) {
                return;  // nothing recorded: skip the section
            }
            text += text.empty() ? "" : "\n";
            text += std::format("══ {} Report ", title);
            for (std::size_t i = title.size(); i < 39; ++i) {
                text += "═";
            }
            text += "\n" + body;
        };
        if (wanted(Report::TIMERS)) {
            section("Timer", stats_.stats_report_to_str());
        }
        if (wanted(Report::COUNTERS)) {
            section("Counter", stats_.counter_report_to_str());
        }
        if (wanted(Report::GAUGES)) {
            section("Gauge", stats_.gauge_report_to_str());
        }
        if (wanted(Report::HISTOGRAMS)) {
            section("Histogram", stats_.histogram_report_to_str());
        }
        if (wanted(Report::SERIES)) {
            section("Series", stats_.series_report_to_str(series_preview_, start_.time_since_epoch().count()));
        }

        while (!text.empty() && text.back() == '\n') {
            text.pop_back();
        }
        if (!text.empty()) {
            log() << text;
        }
    }

   protected:
    [[nodiscard]] auto name() const -> const std::string& { return name_; }

    // ── data ───────────────────────────────────────────────────────────

    cli::ArgParser parser_;  ///< Owned parser; register through `add_*()`, read through `arg()` / `params()`.

   private:
    static constexpr auto LEVELS = cli::make_choices<LoggerLevel>({
        {"debug", LoggerLevel::DEBUG},
        {"info", LoggerLevel::INFO},
        {"warning", LoggerLevel::WARNING},
        {"raw", LoggerLevel::RAW},
        {"success", LoggerLevel::SUCCESS},
        {"error", LoggerLevel::ERROR},
        {"fatal", LoggerLevel::FATAL},
    });
    static constexpr int SIGINT_EXIT_STATUS = 130;
    static constexpr std::size_t DEFAULT_SERIES_PREVIEW = 10;

    /** `from + duration`, saturated to `time_point::max()` instead of overflowing (huge or +inf durations); negative/NaN = `from`. */
    static auto saturating_add(Clock::time_point from, std::chrono::duration<double> duration) -> Clock::time_point {
        if (!(duration.count() > 0.0)) {
            return from;
        }
        // 1 s margin: the double -> integer cast may round past `room` near the clock's limit
        const std::chrono::duration<double> room = Clock::time_point::max() - from - std::chrono::seconds{1};
        if (duration >= room) {
            return Clock::time_point::max();
        }
        return from + std::chrono::duration_cast<Clock::duration>(duration);
    }

    // ── CLI internals ──────────────────────────────────────────────────

    void add_common_args() {
        const auto& def = common_defaults_;
        if (has_common_arg(CommonArg::LOG_LEVEL)) {
            add_choice<Params::LOG_LEVEL>("minimum log level", LEVELS, default_level_);
        }
        if (has_common_arg(CommonArg::LOG_FILE)) {
            add_string<Params::LOG_FILE>("also log to this file (empty = none)").default_val(def.log_file);
        }
        if (has_common_arg(CommonArg::TIME_LIMIT)) {
            add_double<Params::TIME_LIMIT>("time limit in seconds, counted from program start (0 = none)").default_val(def.time_limit).min(0.0);
        }
        if (has_common_arg(CommonArg::MEM_LIMIT)) {
            add_int<Params::MEM_LIMIT>("memory limit in MB (0 = none)").default_val(def.mem_limit).min(0);
        }
        if (has_common_arg(CommonArg::STATS)) {
            add_bool<Params::STATS>("print the stats report").default_val(def.stats);
        }
        if (has_common_arg(CommonArg::SEED)) {
            add_int<Params::SEED>("random seed, for reproducible runs").default_val(def.seed);
        }
        if (has_common_arg(CommonArg::THREADS)) {
            add_int<Params::THREADS>("max threads; capped at the core count").default_val(def.threads).min(1);
        }
        if (has_common_arg(CommonArg::QUIET)) {
            add_bool<Params::QUIET>("no console output: log to the log file only").default_val(def.quiet);
        }
    }

    /** Before `validate`: fix what can be fixed, reject what cannot. */
    void normalize_common_args() {
        if (has_common_arg(CommonArg::THREADS)) {
            const int cores = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
            if (parser_.get<Params::THREADS, int>() > cores) {
                parser_.set<Params::THREADS>(cores);
                add_parse_warning(std::format("this machine has {} cores: using {} threads", cores, cores));
            }
        }
        if (has_common_arg(CommonArg::LOG_FILE)) {
            check_parent_dir(Params::LOG_FILE.view(), parser_.get<Params::LOG_FILE, std::string>());
        }
        if (has_common_arg(CommonArg::QUIET) && parser_.get<Params::QUIET, bool>()) {
            const bool log_file = has_common_arg(CommonArg::LOG_FILE) && !parser_.get<Params::LOG_FILE, std::string>().empty();
            if (!log_file && !logger_.has_file()) {
                throw cli::ParseError("--quiet needs a log file (--log_file), or nothing would be logged");
            }
        }
    }

    void apply_common_args() {
        const auto& def = common_defaults_;
        if (has_common_arg(CommonArg::LOG_FILE)) {
            if (const auto& path = arg<Params::LOG_FILE, std::string>(); !path.empty()) {
                logger_.open_file(path);  // before the level: an open failure must not be filtered out
            }
        }
        if (has_common_arg(CommonArg::LOG_LEVEL)) {
            logger_.set_min_level(arg_choice<Params::LOG_LEVEL>(LEVELS));
        }
        if (has_common_arg(CommonArg::QUIET) && arg<Params::QUIET, bool>()) {
            logger_.set_stdout(false);
        }
        if (has_common_arg(CommonArg::TIME_LIMIT)) {
            if (const double secs = arg<Params::TIME_LIMIT, double>(); secs > 0.0) {
                set_time_limit(std::chrono::duration<double>(secs));
            }
        }
        if (has_common_arg(CommonArg::MEM_LIMIT)) {
            if (const int mb = arg<Params::MEM_LIMIT, int>(); mb > 0) {
                set_memory_limit(static_cast<std::size_t>(mb));
            }
        }
        stats_requested_ = has_common_arg(CommonArg::STATS) ? arg<Params::STATS, bool>() : def.stats;
        seed_ = static_cast<std::uint64_t>(has_common_arg(CommonArg::SEED) ? arg<Params::SEED, int>() : def.seed);
        threads_ = has_common_arg(CommonArg::THREADS) ? arg<Params::THREADS, int>() : def.threads;
    }

    static void check_parent_dir(std::string_view name, const std::string& path) {
        if (path.empty()) {
            return;
        }
        const auto parent = std::filesystem::path(path).parent_path();
        std::error_code err;
        if (!parent.empty() && !std::filesystem::is_directory(parent, err)) {
            throw cli::ParseError(std::format("--{}: directory '{}' does not exist", name, parent.string()));
        }
    }

    // ── file internals ─────────────────────────────────────────────────

    template <typename Stream>
    auto open_stream(const std::string& path, std::ios::openmode mode, std::string_view purpose) -> Stream {
        std::error_code err;
        if (std::filesystem::is_directory(path, err)) {
            log_fatal() << "unable to open '" << path << "' for " << purpose << ": it is a directory";
        }
        Stream stream(path, mode);
        if (!stream.is_open() || !stream.good()) {
            log_fatal() << "unable to open '" << path << "' for " << purpose;
        }
        return stream;
    }

    // ── logging internals ──────────────────────────────────────────────

    /** Name, version, host, pid, local date/time, build, command line, custom lines, parsed parameters. */
    void log_header() {
        std::array<char, 256> host{};
        if (gethostname(host.data(), host.size() - 1) != 0) {
            host[0] = '\0';
        }

        const std::time_t now = std::time(nullptr);
        std::array<char, 32> date{};
        std::tm tm_buf{};
        localtime_r(&now, &tm_buf);
        std::strftime(date.data(), date.size(), "%Y-%m-%d %H:%M:%S", &tm_buf);

        logger_[header_level_] << name_ << (version_.empty() ? "" : " " + version_) << " | host " << host.data() << " | pid " << getpid() << " | "
                               << date.data();
        const std::string compiled = build_time_.empty() ? std::string(__DATE__) + " " + __TIME__ : build_time_;
#ifdef NDEBUG
        constexpr std::string_view kind = "release";
#else
        constexpr std::string_view kind = "debug";
#endif
        logger_[header_level_] << "build: " << compiled << " (" << kind << ")" << (git_hash_.empty() ? "" : " | git " + git_hash_);
        logger_[header_level_] << "cmd: " << cmd_line_;
        for (const auto& line : header_lines_) {
            logger_[header_level_] << line;
        }

        if (header_params_) {
            const auto rows = params_.get_report();
            std::size_t name_width = 0;
            std::size_t type_width = 0;
            for (const auto& row : rows) {
                name_width = std::max(name_width, row.name.size());
                type_width = std::max(type_width, row.type.size());
            }
            logger_[header_level_] << "parameters:";
            for (const auto& row : rows) {
                logger_[header_level_] << std::format("  {:<{}}  {:<{}}  {}", row.name, name_width, row.type, type_width, row.value_str);
            }
        }
#ifndef NDEBUG
        logger_.warning("debug build: debug_check() is enabled");
#endif
    }

    // ── stop internals (async-signal-safe: lock-free atomics only) ─────

    static void raise_stop(StopReason reason) noexcept {
        auto expected = StopReason::NONE;
        stop_reason_.compare_exchange_strong(expected, reason, std::memory_order_acq_rel);
        terminate_flag_ = 1;
    }

    /** Re-arming a limit forgets a stop that limit raised. */
    static void clear_stop(StopReason reason) noexcept {
        auto expected = reason;
        if (stop_reason_.compare_exchange_strong(expected, StopReason::NONE, std::memory_order_acq_rel)) {
            terminate_flag_ = 0;
        }
    }

    static void on_sigint(int /*signal*/) {
        if (interrupt_flag_.exchange(true, std::memory_order_relaxed)) {
            if (termios_saved_) {  // _Exit skips the destructor: give the terminal its ^C echo back (tcsetattr is async-signal-safe)
                tcsetattr(STDIN_FILENO, TCSANOW, &old_termios_);
            }
            _Exit(SIGINT_EXIT_STATUS);
        }
        raise_stop(StopReason::INTERRUPT);
    }

    void release_interrupts() {
        if (!owns_interrupts_) {
            return;
        }
        sigaction(SIGINT, &old_sigint_, nullptr);
        if (termios_saved_) {
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &old_termios_);
            termios_saved_ = false;
        }
        owns_interrupts_ = false;
    }

    // ── rng internals ──────────────────────────────────────────────────

    struct RngState {
        std::mt19937_64 gen;
        bool ready = false;
    };

    static auto rng_state() -> RngState& {
        thread_local RngState state;
        return state;
    }

    // ── data ───────────────────────────────────────────────────────────

    static_assert(std::atomic<StopReason>::is_always_lock_free && std::atomic<bool>::is_always_lock_free, "signal handler needs lock-free atomics");
    static inline std::atomic<StopReason> stop_reason_{StopReason::NONE};
    static inline std::atomic<bool> interrupt_flag_{false};
    static inline volatile std::sig_atomic_t terminate_flag_ = 0;
    static inline struct sigaction old_sigint_{};
    static inline termios old_termios_{};
    static inline bool termios_saved_ = false;

    std::string name_;
    std::string version_;
    std::string git_hash_;
    std::string build_time_;
    Clock::time_point start_;
    Clock::time_point time_end_ = Clock::time_point::max();  ///< global time limit, `max()` = none
    std::size_t memory_limit_mb_ = 0;                        ///< global memory limit, 0 = none
    std::string cmd_line_;
    ParameterRegistry params_;
    CommonDefaults common_defaults_;
    LoggerLevel default_level_;
    Logger logger_;
    std::atomic<int> box_width_{0};  ///< inner width of the open box, 0 = none (see `open_box()`)
    StatsRegistry stats_;
    std::vector<std::string> header_lines_;
    std::vector<std::string> parse_warnings_;
    LoggerLevel header_level_ = LoggerLevel::INFO;
    CommonArg excluded_ = CommonArg::NONE;
    Report excluded_reports_ = Report::NONE;
    std::uint64_t seed_ = 0;
    std::size_t series_preview_ = DEFAULT_SERIES_PREVIEW;
    int threads_ = 1;
    bool header_enabled_ = true;
    bool header_params_ = true;
    bool parsed_ = false;
    bool owns_time_limit_ = false;
    bool owns_memory_limit_ = false;
    bool owns_interrupts_ = false;
    bool stats_requested_ = false;
};

}  // namespace utilz
