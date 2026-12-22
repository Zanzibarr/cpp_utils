// Toy optimizer built on `Software`: minimizes the Rastrigin function with
// parallel random-restart hill climbing.  Read top to bottom — each numbered
// section shows one group of utilities, in the order a real tool would use them.
//
//   ./demo 4                                  # 4 dimensions, defaults
//   ./demo 8 --threads 4 --time_limit 3 --stats true
//   ./demo 2 --target 1e-6 --log_level debug
//   ./demo --help
//
// Press Ctrl+C once to stop cleanly (reports still printed), twice to exit at once.

#include <cmath>
#include <format>
#include <mutex>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

#include "software.hxx"

using namespace std::chrono_literals;
using namespace utilz;

class ToySolver : public Software {
   public:
    // ─── 1. parameter names ──────────────────────────────────────────────────
    // Extend the common names (LOG_LEVEL, TIME_LIMIT, THREADS, ...) with our own.
    struct Params : Software::Params {
        static constexpr CTString DIMS{"dims"};
        static constexpr CTString STEP{"step"};
        static constexpr CTString TARGET{"target"};
        static constexpr CTString SAMPLE_S{"sample_s"};
        static constexpr CTString INIT{"init"};
    };

    // ─── 2. construction ─────────────────────────────────────────────────────
    explicit ToySolver(std::chrono::steady_clock::time_point start)
        : Software("toy_solver", "Minimizes the Rastrigin function by random-restart hill climbing", LoggerConfig{}.with_thread(true), start) {
        set_version("1.0");
        handle_interrupts();  // Ctrl+C -> should_stop() becomes true

        // Tune the common arguments before parse()
        common_defaults().time_limit = 5;           // --time_limit defaults to 5 s
        common_defaults().seed = 42;                // reproducible by default
        exclude_common_args(CommonArg::MEM_LIMIT);  // this toy never allocates much

        // exclude_reports(Report::SERIES);  // print_reports() skips the (long) series
    }

    // ─── 3. command line ─────────────────────────────────────────────────────
    [[nodiscard]] auto parse(int argc, char** argv) -> bool {
        return Software::parse(argc, argv, [this] { register_args(); }, [this] { validate_args(); });
    }

    // ─── 4. the run ──────────────────────────────────────────────────────────
    void run() {
        dims_ = arg<Params::DIMS, int>();
        best_ = std::numeric_limits<double>::infinity();
        histogram_create<"local_opt">(0, 20.0 * dims_, 20);  // must precede histogram_record
        series_create<"incumbent">();

        sampling_phase();
        if (!should_stop()) {
            climbing_phase();
        }

        // Why did we stop? Time limit, Ctrl+C, or request_stop() on reaching the target
        log_warning() << "stopped: " << to_string(stop_reason()) << " after " << std::format("{:.2f}", elapsed_s()) << " s";
        log_success() << std::format("best f = {:.6g}", best_);
        log_info() << "RSS " << memory_mb() << " MB";

        check(best_ >= 0, "Rastrigin is non-negative");  // always-on invariant

        if (stats_requested()) {
            print_reports();  // everything not excluded
        } else {
            print_reports(Report::TIMERS | Report::COUNTERS);  // exactly these
        }
    }

   private:
    void register_args() {
        add_int<Params::DIMS>("problem dimension").positional().default_val(4).min(1).max(64);
        add_double<Params::STEP>('s', "initial hill-climbing step").default_val(0.5).min(1e-9);
        add_double<Params::TARGET>('t', "stop once f <= target").default_val(1e-3).min(0.0);
        add_double<Params::SAMPLE_S>("seconds of pure random sampling before climbing").default_val(0.5).min(0.0);
        add_choice<Params::INIT>("climb start: uniform (random) | ones (all-ones point)", INITS, Init::UNIFORM);
    }

    // Cross-argument checks; throw cli::ParseError to reject the command line
    void validate_args() {
        if (arg<Params::SAMPLE_S, double>() > arg<Params::TIME_LIMIT, double>() && arg<Params::TIME_LIMIT, double>() > 0) {
            set_arg<Params::SAMPLE_S>(arg<Params::TIME_LIMIT, double>() / 2);
            add_parse_warning("sample_s exceeds the time limit: halved to fit");
        }
        if (arg<Params::STEP, double>() > 2 * BOUND) {
            throw cli::ParseError(std::format("--step {} is wider than the search box", arg<Params::STEP, double>()));
        }
        add_header_line("objective: Rastrigin, global minimum f(0) = 0");
    }

    // ─── 5. phase 1: random sampling, bounded by its own deadline ────────────
    void sampling_phase() {
        auto t = scoped_timer<"sampling">();
        const auto box = open_box("Sampling");  // frames this phase's log lines until the scope ends
        const auto phase = deadline(std::chrono::duration<double>(arg<Params::SAMPLE_S, double>()));  // capped at the time limit
        log_info() << "sampling for " << std::format("{:.2f}", phase.remaining_s()) << " s";

        seed_rng(0);
        std::vector<double> x(dims_);
        while (!phase.expired() && !should_stop()) {
            random_point(x);
            counter_inc<"samples">();
            offer(evaluate(x));
        }
    }

    // ─── 6. phase 2: parallel hill climbing until any stop source fires ──────
    void climbing_phase() {
        auto t = scoped_timer<"climbing">();
        log_info() << "climbing on " << threads() << " thread(s), " << std::format("{:.2f}", time_left_s()) << " s left";

        std::vector<std::jthread> workers;
        for (int w = 0; w < threads(); ++w) {
            workers.emplace_back([this, w] { climb_worker(w); });
        }
    }  // jthreads join here

    void climb_worker(int index) {
        seed_rng(static_cast<std::uint64_t>(index) + 1);  // stream depends on role, not scheduling
        std::vector<double> x(dims_);
        std::vector<double> y(dims_);
        std::normal_distribution<double> noise(0.0, 1.0);

        while (!should_stop()) {
            counter_inc<"restarts">();
            if (arg_choice<Params::INIT>(INITS) == Init::ONES) {
                std::fill(x.begin(), x.end(), 1.0);
            } else {
                random_point(x);
            }
            double fx = evaluate(x);
            double step = arg<Params::STEP, double>();
            int moves = 0;

            timer_start<"climb">();
            while (step > 1e-6 && !should_stop()) {
                for (int i = 0; i < dims_; ++i) {
                    y[i] = x[i] + step * noise(rng());
                }
                if (const double fy = evaluate(y); fy < fx) {
                    std::swap(x, y);
                    fx = fy;
                    ++moves;
                    counter_inc<"moves">();
                } else {
                    step *= 0.95;
                }
            }
            timer_stop<"climb">();

            gauge_record<"moves_per_climb">(moves);
            histogram_record<"local_opt">(fx);
            debug_check([&] { return fx == evaluate(x); }, "fx out of sync with x");  // not evaluated with NDEBUG
            offer(fx);
        }
    }

    // ─── helpers ─────────────────────────────────────────────────────────────
    static constexpr double BOUND = 5.12;

    enum class Init { UNIFORM, ONES };
    static constexpr auto INITS = cli::make_choices<Init>({{"uniform", Init::UNIFORM}, {"ones", Init::ONES}});

    void random_point(std::vector<double>& x) {
        std::uniform_real_distribution<double> d(-BOUND, BOUND);
        for (double& xi : x) {
            xi = d(rng());
        }
    }

    auto evaluate(const std::vector<double>& x) -> double {
        counter_inc<"evaluations">();
        double f = 10.0 * static_cast<double>(x.size());
        for (const double xi : x) {
            f += xi * xi - 10.0 * std::cos(2 * std::numbers::pi * xi);
        }
        return f;
    }

    // Thread-safe incumbent update
    void offer(double f) {
        const std::scoped_lock lock(best_mutex_);
        if (f >= best_) {
            return;
        }
        best_ = f;
        series_push<"incumbent">(f);
        log_debug() << std::format("new incumbent {:.6g} at {:.3f} s", f, elapsed_s());
        if (f <= arg<Params::TARGET, double>()) {
            request_stop();  // a stop source like any other
        }
    }

    int dims_ = 0;
    double best_ = 0;
    std::mutex best_mutex_;
};

// ─── 7. main ─────────────────────────────────────────────────────────────────
auto main(int argc, char** argv) -> int {
    const auto start = std::chrono::steady_clock::now();  // time limit counts setup too
    ToySolver solver(start);
    if (!solver.parse(argc, argv)) {
        return 1;
    }
    return solver.run_guarded([&] { solver.run(); });  // exceptions -> logged + EXIT_FAILURE
}
