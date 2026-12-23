# software

> All symbols below live in `namespace utilz`; examples assume `using namespace utilz;`.

**File:** [`software/software.hxx`](../software/software.hxx)
**Dependencies:** [argparser](argparser.md), [logger](logger.md), [stats_registry](stats_registry.md), [limits](limits.md), [parameters](parameters.md)
**Demo:** [`software/demo.cpp`](../software/demo.cpp)

Toolkit base class for CLI software — solvers, experiments, tools. A derived class gets a command-line parser with common arguments, a parameter registry, a logger with an automatic run header, checks, time/memory limits, Ctrl+C handling, per-thread reproducible RNG, named timers and statistics with selectable reports.

`Software` imposes **no execution schedule**: there is no `run()` to override. The derived class calls whatever helpers it needs, whenever it needs them.

## Skeleton

```cpp
#include "software.hxx"

using namespace utilz;

class MySolver : public Software {
   public:
    struct Params : Software::Params {
        static constexpr CTString INPUT{"input"};
    };

    MySolver() : Software("my_solver", "One-line description") {
        set_version("0.1");
        handle_interrupts();
    }

    [[nodiscard]] auto parse(int argc, char** argv) -> bool {
        return Software::parse(argc, argv, [this] { register_args(); });
    }

    void run() {
        auto t = scoped_timer<"solve">();
        while (!should_stop()) {
            counter_inc<"iterations">();
        }
        if (stats_requested()) {
            print_reports();
        }
    }

   private:
    void register_args() { add_string<Params::INPUT>('i', "instance file").require().require_exists(); }
};

auto main(int argc, char** argv) -> int {
    MySolver solver;
    if (!solver.parse(argc, argv)) {
        return 1;
    }
    return solver.run_guarded([&] { solver.run(); });
}
```

## Construction

```cpp
explicit Software(std::string name,
                  std::string description = "",
                  LoggerConfig logger_cfg = {},
                  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now());
```

| Parameter | Meaning |
|-----------|---------|
| `name` | Shown in `--help` and in the header |
| `description` | One-line description shown in `--help` |
| `logger_cfg` | Initial logger configuration. Its `min_level` becomes the default of `--log_level`; `async` can only be chosen here |
| `start` | Origin of `elapsed_s()`, of the time limit and of log timestamps. Pass a time point taken at the top of `main` to include setup time |

The constructor and destructor are protected and the destructor is non-virtual: `Software` is meant to be inherited from, not used through a `Software*`. Copy and move are deleted.

## Command line

### Parsing

```cpp
[[nodiscard]] auto parse(int argc, char** argv,
                         const RegisterCallback& register_args = {},
                         const ValidateCallback& validate = {}) -> bool;
```

`parse()` is public; the registration helpers are protected, so a derived class usually wraps it (see the skeleton). Steps, in order:

1. register the common arguments that are not excluded
2. call `register_args` to register the software-specific ones
3. parse `argv` (`--help` logs the usage and exits)
4. cap `--threads` at the core count and check the directory of `--log_file`
5. take the `params()` snapshot and call `validate`
6. apply the common arguments (logger configured, limits armed)
7. log the header, then the collected parse warnings

Returns `false` on a registration, parse or validation error (the error is logged, followed by the usage), or if called a second time.

### Registering arguments

```cpp
add_int<Name>('n', "description")      // with shorthand -n
add_double<Name>("description")        // no shorthand
add_bool<Name>(...)
add_string<Name>(...)
add_choice<Name>("description", choices, default_enum)   // enum, see below
add_arg<Name, T>(short_name, desc)     // generic; short_name 0 = none
```

Each returns the `cli::Arg&` for further chaining: `.default_val()`, `.min()`, `.max()`, `.allow()`, `.require()`, `.positional()`, `.require_exists()`, `.require_parent()`. `parser_` is a protected data member for anything not covered.

For an argument that selects an enum value, define one [`Choices`](argparser.md#enum-choices) table: it provides the allowed names, the default and the conversion.

```cpp
static constexpr auto MODES = cli::make_choices<Mode>({{"fast", Mode::FAST}, {"exact", Mode::EXACT}});

add_choice<Params::MODE>("search mode", MODES, Mode::FAST).shorthand('m');   // while registering
switch (arg_choice<Params::MODE>(MODES)) { ... }                             // after parsing
```

The stored value is still a `std::string` (`arg<Params::MODE, std::string>()`). Without a default, use `add_string<Name>(...).require().allow(MODES.names())`; `arg_choice` reads it the same way.

Arguments that make sense only for some value of another one go in a [group](argparser.md#groups-of-arguments):

```cpp
add_group<Params::MODE>("Exact search", MODES, {Mode::EXACT}, [this] {
    add_int<Params::DEPTH>("search depth").default_val(3);
});
```

Giving `--depth` in another mode is then a parse error, and `arg<Params::DEPTH, int>()` throws `std::out_of_range`.

### Parameter names

Names are `CTString` constants in a `Params` struct, extended by inheritance:

```cpp
struct Params : Software::Params {
    static constexpr CTString ITERS{"iters"};
};

add_int<Params::ITERS>('n', "max iterations").default_val(100);
int iters = arg<Params::ITERS, int>();
double tl = arg<Params::TIME_LIMIT, double>();   // common names are inherited
```

Plain string literals (`arg<"iters", int>()`) still work.

### Reading values

| Function | Description |
|----------|-------------|
| `params()` | `const ParameterRegistry&` — read-only snapshot of the parsed values |
| `arg<Name, T>()` | Shorthand for `params().get<Name, T>()` |
| `arg_choice<Name>(choices)` | Enum value of an argument registered with `add_choice` |

### Validation helpers

For use inside the `validate` callback. For paths prefer `.require_exists()` / `.require_parent()` at registration, which need no call here. Reject the command line by throwing `cli::ParseError("...")`: it is reported like any other parse error.

| Function | Description |
|----------|-------------|
| `set_arg<Name>(value)` | Overrides a parsed value (normalisation) and keeps `params()` in sync; `min`/`max`/`allow` and the path checks still apply; throws if inactive |
| `add_parse_warning(msg)` | Collects a warning, logged right after the header |
| `add_header_line(line)` | Appends a custom line to the header |
| `make_absolute<Name>()` | Rewrites `--Name` as an absolute, normalised path (empty = untouched) |
| `require_file<Name>()` | Throws unless `--Name` is an existing regular file |
| `require_parent_dir<Name>()` | Throws unless the directory of `--Name` exists (empty path = ok) |
| `open_input(path)` / `open_input<Name>()` | Opens a file for reading, returns `std::ifstream`; logs FATAL on any error |
| `open_output(path)` / `open_output<Name>()` | Same, for writing (`std::ofstream`) |

### Common arguments

| Flag | Type | Default | Effect |
|------|------|---------|--------|
| `--log_level` | string | `logger_cfg.min_level` | Minimum log level: `debug`, `info`, `warning`, `raw`, `success`, `error`, `fatal` |
| `--log_file` | string | empty | Also log to this file (plain text); its directory is checked |
| `--time_limit` | double | 0 | Time budget in seconds, counted from `start` (0 = none) |
| `--mem_limit` | int | 0 | RSS limit in MB (0 = none) |
| `--stats` | bool | false | Sets `stats_requested()` |
| `--seed` | int | 0 | Seed of the per-thread RNG |
| `--threads` | int | 1 | Thread budget, capped at the core count (with a warning) |
| `--quiet` | bool | false | No console output: log to the log file only. Rejected without a log file |

Opt out of any of them, and change their defaults, before `parse()`:

```cpp
exclude_common_args(CommonArg::LOG_FILE | CommonArg::MEM_LIMIT);  // cumulative
common_defaults().threads = 16;
common_defaults().time_limit = 60;

has_common_arg(CommonArg::SEED);   // true if registered
```

Excluded names become free for the derived class to register.

## Logging

| Function | Description |
|----------|-------------|
| `log()` | Stream at `RAW` level |
| `log_debug()`, `log_info()`, `log_warning()`, `log_success()`, `log_error()` | Stream at that level |
| `log_fatal()` | Stream at `FATAL`; **aborts** the process once flushed |
| `log_at(level)` | Stream at a runtime level |
| `open_box(title, width = 70)` | Opens a box; returns the `BoxScope` that closes it |
| `logger()` | `Logger&` — full control: `set_config()`, `set_min_level()`, `open_file()`, `set_colors()`, ... Writes through it bypass boxes |

The log helpers return a `LogStream`: a `Logger::log_stream` that frames its message while a box is open.

```cpp
log_info() << "read " << n << " facts";
log_debug() << "x = " << x;   // formats nothing below the minimum level
```

Below the minimum level a stream formats nothing, but its operands are still evaluated: guard expensive debug output with a level check.

### Boxes

`open_box(title, width)` logs a top border with the title at `INFO`. Until the returned `BoxScope` is destroyed, every line logged through `Software` is framed as `| text |`, padded to `width` characters. This includes the derived class's lines and those of `Software` itself: limit warnings, check failures, reports, `open_output()` failures. Each line of a multi-line message is framed separately. When the scope is destroyed, also by an exception such as `Stopped`, it logs the bottom border at `INFO`.

```cpp
for (int t = 1;; ++t) {
    const auto box = open_box(std::format("Horizon T = {}", t));
    log_info() << "solving...";   // [  INFO ] | solving...          |
}                                  // bottom border
```

- Width counts bytes: longer lines overflow the right border, and non-ASCII or colored text misaligns it.
- Boxes do not nest: `open_box()` throws `std::logic_error` while one is open.
- The box is per instance, not per thread: lines from any thread are framed while it is open.
- A message below the minimum level is still not formatted.

### Header

At the end of `parse()` a header is logged, after the whole command line (common and custom arguments) has been parsed and validated:

```
toy_solver 1.0 | host ZanzAir.local | pid 47880 | 2026-10-27 18:33:09
build: Oct 27 2026 18:33:06 (debug) | git a1b2c3d   ← set_build_info()
cmd: ./demo --threads 999
objective: (x - 42)^2                       ← add_header_line()
parameters:
  log_level   string  "info"
  time_limit  double  0
  threads     int     8
  iters       int     100000
```

| Function | Description |
|----------|-------------|
| `set_version(str)` | Version shown on the first line |
| `set_build_info(git_hash, build_time = "")` | Shown on the build line: `build: <build_time> (debug) \| git <git_hash>`. Without `build_time`, the compile time of the TU including `software.hxx` |
| `add_header_line(line)` | Custom line, before or during `parse()` |
| `set_header_level(level)` | Level of the header (default `INFO`): it is shown only if that level passes the filter |
| `enable_header(bool)` | Disables the whole header |
| `enable_header_params(bool)` | Disables just the parameters table |

Debug builds (no `NDEBUG`) also log a warning that `debug_check()` is enabled. The build date is the compile time of the translation unit including `software.hxx`.

## Checks

```cpp
check(sol.size() <= m, "too many actions");          // always on
debug_check(is_sorted(v), "v must be sorted");        // compiled out with NDEBUG
debug_check([&] { return verify(sol); }, "invalid");  // callable: not even evaluated in release
```

A failed check logs `FATAL` with the caller's function, file and line (via `std::source_location`, no macros) and aborts.

## Running guarded

```cpp
template <typename F>
auto run_guarded(F&& fn) -> int;
```

Runs `fn` and returns its result if it returns an integer, `EXIT_SUCCESS` if it returns `void`. Any escaping exception is logged as an error — `std::bad_alloc` as "out of memory" — and turns into `EXIT_FAILURE`.

## Time

| Function | Description |
|----------|-------------|
| `elapsed_s()` | Seconds since `start` |
| `set_time_limit(budget)` | Arms the time limit as a total budget from `start`; replaces the previous one; fires at once if already spent |
| `cancel_time_limit()` | Disarms it |
| `time_limit_s()` | Configured budget (0 = none) |
| `time_left_s()` | Seconds left (+inf without a limit, 0 once spent) — e.g. for an external solver's own limit |
| `time_up()` | `true` once the limit fired (~1 ns) |
| `deadline(duration)` | `Deadline` `duration` from now, capped at the time limit |
| `deadline()` | `Deadline` at the time limit |

```cpp
const auto phase = deadline(10s);   // never beyond the global time limit
while (!phase.expired() && !should_stop()) {
    improve();
}
cpx_time_limit = time_left_s();
```

`Deadline` has `expired()`, `remaining_s()` and `end()`. Polling it reads the clock (~20 ns); prefer `should_stop()` in the tightest loops.

## Memory

| Function | Description |
|----------|-------------|
| `memory_mb()` | Current RSS in MB (0 if sampling fails) |
| `set_memory_limit(mb)` | Arms the RSS limit; replaces the previous one |
| `cancel_memory_limit()` | Disarms it |
| `memory_limit_mb()` | Configured limit (0 = none) |
| `memory_up()` | `true` once the limit fired |

## Stopping

Every stop source — time limit, memory limit, Ctrl+C, `request_stop()` — is seen by one cheap poll:

```cpp
while (!should_stop()) { ... }
log_warning() << "stopped: " << to_string(stop_reason());
```

| Function | Description |
|----------|-------------|
| `should_stop()` | Any stop source fired (a few relaxed loads) |
| `stop_reason()` | First reason raised: `StopReason::NONE`, `TIME_LIMIT`, `MEMORY_LIMIT`, `INTERRUPT`, `REQUESTED` |
| `to_string(reason)` | Human-readable name |
| `stop_point()` | Throws `Software::Stopped` (a `std::exception`) if `should_stop()` |
| `request_stop()` | Stop from code (e.g. optimality proven) |
| `handle_interrupts(hide_echo = true)` | Installs a SIGINT handler: first Ctrl+C → cooperative stop, second → immediate exit (status 130). Optionally hides the `^C` echo. Restored on destruction |
| `interrupted()` | `true` once Ctrl+C was pressed |
| `terminate_flag()` | `volatile std::sig_atomic_t*` set to 1 by every stop source, for code polling a plain int |

```cpp
CPXsetterminate(env, terminate_flag());   // CPLEX stops on any stop source
```

For deep phases that can be abandoned, `stop_point()` unwinds to one handler instead of threading a flag through every return. `run_guarded()` does not catch `Stopped` specially: catch it yourself, or it becomes an "unhandled exception" and `EXIT_FAILURE`. Never let it cross C code (signal handlers, solver callbacks).

```cpp
try {
    for (const auto& item : items) { stop_point(); build(item); }
    solve();
} catch (const Stopped&) {
    log_warning() << "stopped early: " << to_string(stop_reason());
}
```

A second Ctrl+C exits with `_Exit`: buffered output not yet flushed is lost.

## Random numbers

One generator per thread, seeded from `seed()` and a logical worker index, so a thread's stream depends on its role, not on scheduling:

```cpp
pool.submit([this, i] {
    seed_rng(i);                                  // once, at worker startup
    std::uniform_int_distribution<int> d(0, 9);
    int v = d(rng());
});
```

| Function | Description |
|----------|-------------|
| `seed()` / `set_seed(s)` | Seed of the run (`--seed`) |
| `seed_rng(index)` | Seeds the calling thread's `std::mt19937_64` from `splitmix64(seed ^ (index + 1))` |
| `rng()` | The calling thread's generator (seeded as worker 0 if `seed_rng()` was never called) |
| `splitmix64(x)` | The mixing function, `constexpr` |

## Threads

`threads()` returns `--threads` (capped at `std::thread::hardware_concurrency()`), or `common_defaults().threads` if excluded. `Software` does not create threads itself.

## Timers

Named timers are stored in the stats registry (per thread, lock-free on the hot path) and appear in the timer report.

| Function | Description |
|----------|-------------|
| `scoped_timer<Name>()` | RAII: `auto t = scoped_timer<"phase">();` |
| `timer_start<Name>()` / `timer_stop<Name>()` | Manual start/stop; each pair is one sample |
| `timer_running<Name>()` | Whether it is running on this thread |
| `timer_elapsed<Name, Unit = seconds>()` | Accumulated time on this thread, including the running lap |
| `timer_stats<Name>()` | `TimerStats` on this thread (ns) |
| `timer_reset<Name>()` | Clears it on all threads |

## Statistics

Thin wrappers over the [stats_registry](stats_registry.md) primitives; `stats()` gives direct access for anything else.

| Type | Functions |
|------|-----------|
| Counters (atomic) | `counter_inc`, `counter_dec`, `counter_set`, `counter_get`, `counter_ref`, `counter_reset` |
| Gauges (Welford) | `gauge_record`, `gauge_get`, `gauge_reset` |
| Histograms | `histogram_create(low, high, buckets)`, `histogram_record`, `histogram_get`, `histogram_reset` |
| Series | `series_create`, `series_push`, `series_get`, `series_get_rel`, `series_reset`, `series_set_origin`, `series_clear_origin` |

```cpp
counter_inc<"nodes">();
gauge_record<"lp_time">(t);
histogram_create<"depth">(0, 100, 20);   // before recording, else [0, 1)
histogram_record<"depth">(d);
series_push<"incumbent">(cost);
for (auto [t, v] : series_get_rel<"incumbent">()) { ... }   // {seconds since start, value}
series_set_origin<"incumbent">();   // report times from now (e.g. solve start) instead of program start
```

### Reports

```cpp
exclude_reports(Report::SERIES | Report::HISTOGRAMS);   // default: all
print_reports();                                        // all but the excluded
print_reports(Report::TIMERS | Report::COUNTERS);       // exactly these
```

Reports are logged at `RAW` level, so they reach the console and the log file. Like any `RAW` message, they are filtered out at `--log_level success` and above.

Series times in the report are relative to the `Software` start time (the `start` constructor argument), i.e. the same clock as `elapsed_s()`, unless the series has its own origin (`series_set_origin<Name>()`, e.g. the start of a solve). `series_get_rel()` always uses the start time.

`Report` values: `TIMERS`, `COUNTERS`, `GAUGES`, `HISTOGRAMS`, `SERIES`, `NONE`, `ALL`. `stats_requested()` is `true` when `--stats` was passed.

The report API (`stats()`, `stats_requested()`, `exclude_reports()`, `has_report()`, `print_reports()`, `set_series_preview()`) is public, so `main` can call `solver.print_reports()` after `run_guarded()`.

## Output

Everything `Software` prints goes through the logger — header, parse errors, `--help`, parse warnings, limit and interrupt warnings, check failures, reports — so a log file receives the whole run. Usage, help and reports are `RAW` messages (no prefix).

## Process-wide state

Per instance: parser, parameters, logger, stats registry, header settings.

Process-wide (one per program): the time and memory limits (`global_limits`), the stop state and `terminate_flag()`, the SIGINT handler, and the per-thread RNG. With two `Software` objects alive, the second `set_time_limit()` replaces the first.

## Build

```bash
g++ -std=c++20 -pthread -O2 software/demo.cpp -o software/demo
```

POSIX only (`sigaction`, `termios`, `gethostname`).
