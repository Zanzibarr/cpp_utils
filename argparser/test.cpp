/**
 * @file test.cpp
 * @brief Unit tests for ArgParser.
 *
 * Build (C++20):
 *   g++ -std=c++20 -O2 test.cpp -o test && ./test
 *
 * NOTE: `expect(parser.get<"name", T>())` cannot be used directly because the
 * preprocessor splits on the comma inside `<>`. Results are captured in local
 * variables first.
 */

#include <array>
#include <fstream>

#include "../testing/test_main.hpp"
#include "argparser.hxx"

using namespace utilz;

// ─────────────────────────────────────────────────────────────────────────────
// Helper — builds argc / argv from an initializer list of string literals.
// ─────────────────────────────────────────────────────────────────────────────

struct Args {
    std::vector<std::string> strs;
    std::vector<char*> ptrs;

    Args(std::initializer_list<const char*> args) {
        for (auto s : args) {
            strs.emplace_back(s);
        }
        for (auto& s : strs) {
            ptrs.push_back(s.data());
        }
    }

    int argc() const { return static_cast<int>(ptrs.size()); }
    char** argv() { return ptrs.data(); }
};

// ─────────────────────────────────────────────────────────────────────────────
// Basic parsing
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("basic parsing")

TEST_CASE("parse int argument from CLI") {
    cli::ArgParser parser("prog");
    parser.add<"ap_epochs", int>().description("Num epochs");

    Args args{"prog", "--ap_epochs", "10"};
    parser.parse(args.argc(), args.argv());
    int val = parser.get<"ap_epochs", int>();
    expect(val).to_equal(10);
}

TEST_CASE("parse double argument from CLI") {
    cli::ArgParser parser("prog");
    parser.add<"ap_lr", double>().description("Learning rate");

    Args args{"prog", "--ap_lr", "0.01"};
    parser.parse(args.argc(), args.argv());
    double val = parser.get<"ap_lr", double>();
    expect(val).to_approx_equal(0.01);
}

TEST_CASE("parse bool argument without explicit value (flag style)") {
    cli::ArgParser parser("prog");
    parser.add<"ap_verbose", bool>().description("Verbose output");

    Args args{"prog", "--ap_verbose"};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_verbose", bool>();
    expect(val).to_be_true();
}

TEST_CASE("parse bool argument with explicit value true") {
    cli::ArgParser parser("prog");
    parser.add<"ap_flag", bool>();

    Args args{"prog", "--ap_flag", "true"};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_flag", bool>();
    expect(val).to_be_true();
}

TEST_CASE("parse bool argument with explicit value false") {
    cli::ArgParser parser("prog");
    parser.add<"ap_bflag", bool>();

    Args args{"prog", "--ap_bflag", "false"};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_bflag", bool>();
    expect(val).to_be_false();
}

TEST_CASE("parse string argument from CLI") {
    cli::ArgParser parser("prog");
    parser.add<"ap_model", std::string>().description("Model name");

    Args args{"prog", "--ap_model", "resnet50"};
    parser.parse(args.argc(), args.argv());
    std::string val = parser.get<"ap_model", std::string>();
    expect(val).to_equal(std::string{"resnet50"});
}

TEST_CASE("parse multiple arguments of different types") {
    cli::ArgParser parser("prog");
    parser.add<"ap_mix_n", int>();
    parser.add<"ap_mix_lr", double>();
    parser.add<"ap_mix_s", std::string>();
    parser.add<"ap_mix_v", bool>();

    Args args{"prog", "--ap_mix_n", "5", "--ap_mix_lr", "0.001", "--ap_mix_s", "sgd", "--ap_mix_v", "true"};
    parser.parse(args.argc(), args.argv());

    int mix_n = parser.get<"ap_mix_n", int>();
    double mix_lr = parser.get<"ap_mix_lr", double>();
    std::string mix_s = parser.get<"ap_mix_s", std::string>();
    bool mix_v = parser.get<"ap_mix_v", bool>();

    expect(mix_n).to_equal(5);
    expect(mix_lr).to_approx_equal(0.001);
    expect(mix_s).to_equal(std::string{"sgd"});
    expect(mix_v).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// Short flags
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("short flags")

TEST_CASE("short flag resolves to the correct argument") {
    cli::ArgParser parser("prog");
    parser.add<"ap_sh_epochs", int>().shorthand('e');

    Args args{"prog", "-e", "20"};
    parser.parse(args.argc(), args.argv());
    int val = parser.get<"ap_sh_epochs", int>();
    expect(val).to_equal(20);
}

TEST_CASE("unknown short flag throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_sh_n", int>();

    Args args{"prog", "-z", "1"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Default values
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("default values")

TEST_CASE("default int is used when flag is absent") {
    cli::ArgParser parser("prog");
    parser.add<"ap_def_n", int>().default_val(42);

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    int val = parser.get<"ap_def_n", int>();
    expect(val).to_equal(42);
}

TEST_CASE("default double is used when flag is absent") {
    cli::ArgParser parser("prog");
    parser.add<"ap_def_lr", double>().default_val(0.01);

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    double val = parser.get<"ap_def_lr", double>();
    expect(val).to_approx_equal(0.01);
}

TEST_CASE("default bool is used when flag is absent") {
    cli::ArgParser parser("prog");
    parser.add<"ap_def_b", bool>().default_val(true);

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_def_b", bool>();
    expect(val).to_be_true();
}

TEST_CASE("default string is used when flag is absent") {
    cli::ArgParser parser("prog");
    parser.add<"ap_def_s", std::string>().default_val(std::string{"adam"});

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    std::string val = parser.get<"ap_def_s", std::string>();
    expect(val).to_equal(std::string{"adam"});
}

TEST_CASE("CLI value overrides default") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ov_n", int>().default_val(1);

    Args args{"prog", "--ap_ov_n", "99"};
    parser.parse(args.argc(), args.argv());
    int val = parser.get<"ap_ov_n", int>();
    expect(val).to_equal(99);
}

// ─────────────────────────────────────────────────────────────────────────────
// Required arguments
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("required arguments")

TEST_CASE("missing required argument throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_req_n", int>().require();

    Args args{"prog"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("providing a required argument does not throw") {
    cli::ArgParser parser("prog");
    parser.add<"ap_req_ok", int>().require();

    Args args{"prog", "--ap_req_ok", "5"};
    expect_no_throw(parser.parse(args.argc(), args.argv()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Error conditions
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("error conditions")

TEST_CASE("unknown long flag throws ParseError") {
    cli::ArgParser parser("prog");

    Args args{"prog", "--ap_unknown", "1"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("duplicate CLI argument throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_dup", int>();

    Args args{"prog", "--ap_dup", "1", "--ap_dup", "2"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("duplicate argument registration throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_dreg", int>();
    expect_throws(cli::ParseError, parser.add<"ap_dreg", int>());
}

TEST_CASE("flag without value throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_noval", int>();

    Args args{"prog", "--ap_noval"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("invalid int value throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_badint", int>();

    Args args{"prog", "--ap_badint", "notanumber"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("invalid double value throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_baddbl", double>();

    Args args{"prog", "--ap_baddbl", "notanumber"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Validation — min / max / choices
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("validation — min / max / choices")

TEST_CASE("value below min throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_min", int>().min(5);

    Args args{"prog", "--ap_min", "3"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("nan is rejected when min or max is set") {
    cli::ArgParser parser("prog");
    parser.add<"ap_nan", double>().min(0.0).max(1.0);

    Args args{"prog", "--ap_nan", "nan"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("value at min is accepted") {
    cli::ArgParser parser("prog");
    parser.add<"ap_minat", int>().min(5);

    Args args{"prog", "--ap_minat", "5"};
    expect_no_throw(parser.parse(args.argc(), args.argv()));
}

TEST_CASE("value above max throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_max", int>().max(10);

    Args args{"prog", "--ap_max", "11"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("value at max is accepted") {
    cli::ArgParser parser("prog");
    parser.add<"ap_maxat", int>().max(10);

    Args args{"prog", "--ap_maxat", "10"};
    expect_no_throw(parser.parse(args.argc(), args.argv()));
}

TEST_CASE("value not in choices throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ch", std::string>().allow<std::string>({"adam", "sgd"});

    Args args{"prog", "--ap_ch", "rmsprop"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("value in choices is accepted") {
    cli::ArgParser parser("prog");
    parser.add<"ap_chok", std::string>().allow<std::string>({"adam", "sgd"});

    Args args{"prog", "--ap_chok", "sgd"};
    expect_no_throw(parser.parse(args.argc(), args.argv()));
}

TEST_CASE("allow takes an existing range as choices") {
    static constexpr std::array<std::string_view, 2> opts{"adam", "sgd"};
    cli::ArgParser parser("prog");
    parser.add<"ap_arng", std::string>().allow(opts);

    Args ok{"prog", "--ap_arng", "sgd"};
    expect_no_throw(parser.parse(ok.argc(), ok.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_arng2", std::string>().allow(opts);
    Args bad{"prog", "--ap_arng2", "rmsprop"};
    expect_throws(cli::ParseError, parser2.parse(bad.argc(), bad.argv()));

    const std::vector<int> nums{1, 2, 3};
    cli::ArgParser parser3("prog");
    parser3.add<"ap_arng3", int>().allow(nums);
    Args badn{"prog", "--ap_arng3", "4"};
    expect_throws(cli::ParseError, parser3.parse(badn.argc(), badn.argv()));
}

TEST_CASE("allow range combines with a predicate") {
    const std::vector<int> nums{1, 2, 3};
    cli::ArgParser parser("prog");
    parser.add<"ap_rpc", int>().allow(nums).allow([](int v) { return v != 2; });
    Args ok{"prog", "--ap_rpc", "3"};
    expect_no_throw(parser.parse(ok.argc(), ok.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_rpc2", int>().allow(nums).allow([](int v) { return v != 2; });
    Args rejected{"prog", "--ap_rpc2", "2"};  // in the range, rejected by the predicate
    expect_throws(cli::ParseError, parser2.parse(rejected.argc(), rejected.argv()));
}

TEST_CASE("allow range with wrong value type throws ParseError") {
    cli::ArgParser parser("prog");
    auto& arg = parser.add<"ap_rwt", int>();
    const std::vector<std::string> strs{"a"};
    expect_throws(cli::ParseError, arg.allow(strs));
}

TEST_CASE("allow generator returning an array still works") {
    cli::ArgParser parser("prog");
    parser.add<"ap_agarr", std::string>().allow([] { return std::array<std::string, 2>{"adam", "sgd"}; });
    Args bad{"prog", "--ap_agarr", "rmsprop"};
    expect_throws(cli::ParseError, parser.parse(bad.argc(), bad.argv()));
}

TEST_CASE("allow generator adds its values as choices") {
    cli::ArgParser parser("prog");
    parser.add<"ap_agen", std::string>().allow([] { return std::vector<std::string>{"adam", "sgd"}; });

    Args ok{"prog", "--ap_agen", "sgd"};
    expect_no_throw(parser.parse(ok.argc(), ok.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_agen2", std::string>().allow([] { return std::vector<std::string>{"adam", "sgd"}; });
    Args bad{"prog", "--ap_agen2", "rmsprop"};
    expect_throws(cli::ParseError, parser2.parse(bad.argc(), bad.argv()));
}

TEST_CASE("allow generator is evaluated once, at allow() time") {
    int calls = 0;
    cli::ArgParser parser("prog");
    parser.add<"ap_agcnt", int>().allow([&] {
        ++calls;
        return std::vector<int>{1, 2};
    });
    Args args{"prog", "--ap_agcnt", "2"};
    parser.parse(args.argc(), args.argv());
    expect(calls).to_equal(1);
}

TEST_CASE("allow generator with wrong value type throws ParseError") {
    cli::ArgParser parser("prog");
    auto& arg = parser.add<"ap_agty", int>();
    expect_throws(cli::ParseError, arg.allow([] { return std::vector<std::string>{"a"}; }));
}

TEST_CASE("allow predicate accepts and rejects int values") {
    cli::ArgParser parser("prog");
    parser.add<"ap_apint", int>().allow([](int v) { return v % 2 == 0; });
    Args ok{"prog", "--ap_apint", "4"};
    expect_no_throw(parser.parse(ok.argc(), ok.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_apint2", int>().allow([](int v) { return v % 2 == 0; });
    Args bad{"prog", "--ap_apint2", "3"};
    expect_throws(cli::ParseError, parser2.parse(bad.argc(), bad.argv()));
}

TEST_CASE("allow predicate works for string and double") {
    cli::ArgParser parser("prog");
    parser.add<"ap_apstr", std::string>().allow([](const std::string& v) { return v.starts_with("opt_"); });
    parser.add<"ap_apdbl", double>().allow([](double v) { return v > 0.0; });
    Args ok{"prog", "--ap_apstr", "opt_a", "--ap_apdbl", "1.5"};
    expect_no_throw(parser.parse(ok.argc(), ok.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_apstr2", std::string>().allow([](const std::string& v) { return v.starts_with("opt_"); });
    Args bad{"prog", "--ap_apstr2", "x"};
    expect_throws(cli::ParseError, parser2.parse(bad.argc(), bad.argv()));
}

TEST_CASE("allow predicate applies to set()") {
    cli::ArgParser parser("prog");
    parser.add<"ap_apset", int>().allow([](int v) { return v < 10; });
    expect_throws(cli::ParseError, parser.set<"ap_apset">(11));
}

TEST_CASE("allow predicate combines with choices and min") {
    cli::ArgParser parser("prog");
    parser.add<"ap_apcomb", int>().allow({1, 2, 3}).allow([](int v) { return v != 2; }).min(1);
    Args bad{"prog", "--ap_apcomb", "2"};
    expect_throws(cli::ParseError, parser.parse(bad.argc(), bad.argv()));

    cli::ArgParser parser2("prog");
    parser2.add<"ap_apcomb2", int>().allow({1, 2, 3}).allow([](int v) { return v != 2; });
    Args ok{"prog", "--ap_apcomb2", "3"};
    expect_no_throw(parser2.parse(ok.argc(), ok.argv()));
}

TEST_CASE("allow with callable of wrong parameter type throws ParseError") {
    cli::ArgParser parser("prog");
    auto& arg = parser.add<"ap_apwrong", int>();
    expect_throws(cli::ParseError, arg.allow([](const std::vector<int>&) { return true; }));
}

// ─────────────────────────────────────────────────────────────────────────────
// has() and get()
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("has() and get()")

TEST_CASE("has() returns false when argument was not provided and has no default") {
    cli::ArgParser parser("prog");
    parser.add<"ap_has_no", int>();

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    expect(parser.has<"ap_has_no">()).to_be_false();
}

TEST_CASE("has() returns true after parsing a provided argument") {
    cli::ArgParser parser("prog");
    parser.add<"ap_has_yes", int>();

    Args args{"prog", "--ap_has_yes", "1"};
    parser.parse(args.argc(), args.argv());
    expect(parser.has<"ap_has_yes">()).to_be_true();
}

TEST_CASE("has() returns true when a default value was used") {
    cli::ArgParser parser("prog");
    parser.add<"ap_has_def", int>().default_val(0);

    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    expect(parser.has<"ap_has_def">()).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// set() — programmatic value injection
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("set() — programmatic injection")

TEST_CASE("set() succeeds for a registered argument") {
    cli::ArgParser parser("prog");
    parser.add<"ap_set_n", int>().default_val(0);
    expect_no_throw(parser.set<"ap_set_n">(77));
}

TEST_CASE("set() throws ParseError for unknown argument name") {
    cli::ArgParser parser("prog");
    expect_throws(cli::ParseError, parser.set<"ap_set_unk">(1));
}

// ─────────────────────────────────────────────────────────────────────────────
// argparser_parse() wrapper
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("argparser_parse() wrapper")

TEST_CASE("argparser_parse returns true on success") {
    cli::ArgParser parser("prog");
    parser.add<"ap_wrap_n", int>().default_val(0);

    Args args{"prog"};
    bool result = argparser_parse(parser, args.argc(), args.argv());
    expect(result).to_be_true();
}

TEST_CASE("argparser_parse returns false on ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_wrap_req", int>().require();

    // suppress error output to stderr during the test
    std::streambuf* old_cerr = std::cerr.rdbuf();
    std::ostringstream sink;
    std::cerr.rdbuf(sink.rdbuf());

    Args args{"prog"};  // missing required arg
    bool result = argparser_parse(parser, args.argc(), args.argv());

    std::cerr.rdbuf(old_cerr);
    expect(result).to_be_false();
}

TEST_CASE("argparser_parse with lambda callback invokes callback on success") {
    cli::ArgParser parser("prog");
    parser.add<"ap_cb_n", int>().default_val(5);

    bool called = false;
    Args args{"prog"};
    argparser_parse(parser, args.argc(), args.argv(), [&called](cli::ArgParser&) { called = true; });
    expect(called).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// TOML config loading
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("TOML config loading")

TEST_CASE("values loaded from a TOML file are used when no CLI override") {
    const std::string path = "/tmp/argparser_test.toml";
    {
        std::ofstream f(path);
        f << "ap_toml_n = 99\n";
        f << "ap_toml_s = \"hello\"\n";
    }

    cli::ArgParser parser("prog");
    parser.add<"ap_toml_n", int>().default_val(0);
    parser.add<"ap_toml_s", std::string>().default_val(std::string{""});

    Args args{"prog", "--config", path.c_str()};
    parser.parse(args.argc(), args.argv());

    int toml_n = parser.get<"ap_toml_n", int>();
    std::string toml_s = parser.get<"ap_toml_s", std::string>();

    expect(toml_n).to_equal(99);
    expect(toml_s).to_equal(std::string{"hello"});
}

TEST_CASE("CLI value overrides TOML config") {
    const std::string path = "/tmp/argparser_test2.toml";
    {
        std::ofstream f(path);
        f << "ap_toml_ov = 1\n";
    }

    cli::ArgParser parser("prog");
    parser.add<"ap_toml_ov", int>().default_val(0);

    Args args{"prog", "--config", path.c_str(), "--ap_toml_ov", "42"};
    parser.parse(args.argc(), args.argv());

    int ov = parser.get<"ap_toml_ov", int>();
    expect(ov).to_equal(42);
}

TEST_CASE("nonexistent config file throws ParseError") {
    cli::ArgParser parser("prog");
    parser.add<"ap_toml_ne", int>().default_val(0);

    Args args{"prog", "--config", "/tmp/this_file_does_not_exist_xyz.toml"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("unknown key in TOML file throws ParseError") {
    const std::string path = "/tmp/argparser_test3.toml";
    {
        std::ofstream f(path);
        f << "ap_toml_badkey = 1\n";
    }

    cli::ArgParser parser("prog");  // ap_toml_badkey is not registered

    Args args{"prog", "--config", path.c_str()};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("bool value loaded from TOML file") {
    const std::string path = "/tmp/argparser_test_bool.toml";
    {
        std::ofstream f(path);
        f << "ap_toml_bool = true\n";
    }
    cli::ArgParser parser("prog");
    parser.add<"ap_toml_bool", bool>().default_val(false);
    Args args{"prog", "--config", path.c_str()};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_toml_bool", bool>();
    expect(val).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// parse() overload with std::function callback
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("parse() with std::function callback")

TEST_CASE("parse(argc, argv, std::function) invokes callback on success") {
    cli::ArgParser parser("prog");
    parser.add<"ap_scb_n", int>().default_val(0);

    bool called = false;
    std::function<void(cli::ArgParser&)> cb = [&called](cli::ArgParser&) { called = true; };
    Args args{"prog"};
    parser.parse(args.argc(), args.argv(), std::move(cb));
    expect(called).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// argparser_parse() std::function overload
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("argparser_parse() std::function overload")

TEST_CASE("argparser_parse with std::function callback invokes it on success") {
    cli::ArgParser parser("prog");
    parser.add<"ap_sfn_n", int>().default_val(0);

    bool called = false;
    std::function<void(cli::ArgParser&)> cb = [&called](cli::ArgParser&) { called = true; };
    Args args{"prog"};
    bool result = argparser_parse(parser, args.argc(), args.argv(), cb);
    expect(result).to_be_true();
    expect(called).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// parameters() accessor
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("parameters() accessor")

TEST_CASE("parameters() returns the underlying ParameterRegistry") {
    cli::ArgParser parser("prog");
    parser.add<"ap_preg_n", int>().default_val(5);
    Args args{"prog"};
    parser.parse(args.argc(), args.argv());
    const auto& reg = parser.parameters();
    int val = reg.get<"ap_preg_n", int>();
    expect(val).to_equal(int{5});
}

// ─────────────────────────────────────────────────────────────────────────────
// value_to_string (exercised via print_help)
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("print_help exercises value_to_string")

TEST_CASE("print_help does not throw with int default and range") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ph_n", int>().default_val(10).min(0).max(100);
    std::streambuf* old = std::cout.rdbuf();
    std::ostringstream sink;
    std::cout.rdbuf(sink.rdbuf());
    expect_no_throw(parser.print_help());
    std::cout.rdbuf(old);
}

TEST_CASE("print_help does not throw with string choices") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ph_s", std::string>().default_val(std::string{"adam"}).allow<std::string>({"adam", "sgd"});
    std::streambuf* old = std::cout.rdbuf();
    std::ostringstream sink;
    std::cout.rdbuf(sink.rdbuf());
    expect_no_throw(parser.print_help());
    std::cout.rdbuf(old);
}
// ─────────────────────────────────────────────────────────────────────────────
// Positional arguments
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("positional arguments")

TEST_CASE("positionals are filled in registration order") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_in", std::string>().positional();
    parser.add<"ap_pos_out", std::string>().positional();
    Args args{"prog", "a.txt", "b.txt"};
    parser.parse(args.argc(), args.argv());
    std::string in = parser.get<"ap_pos_in", std::string>();
    std::string out = parser.get<"ap_pos_out", std::string>();
    expect(in).to_equal(std::string{"a.txt"});
    expect(out).to_equal(std::string{"b.txt"});
}

TEST_CASE("positional given as --name is skipped by bare tokens") {
    cli::ArgParser parser("prog");
    parser.add<"ap_posn_in", std::string>().positional();
    parser.add<"ap_posn_out", std::string>().positional();
    Args args{"prog", "--ap_posn_in", "a.txt", "b.txt"};
    parser.parse(args.argc(), args.argv());
    std::string in = parser.get<"ap_posn_in", std::string>();
    std::string out = parser.get<"ap_posn_out", std::string>();
    expect(in).to_equal(std::string{"a.txt"});
    expect(out).to_equal(std::string{"b.txt"});
}

TEST_CASE("extra bare token throws") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_extra", std::string>().positional();
    Args args{"prog", "a", "b"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

TEST_CASE("single-digit negative number fills an int positional") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_neg", int>().positional();
    Args args{"prog", "-5"};
    parser.parse(args.argc(), args.argv());
    int val = parser.get<"ap_pos_neg", int>();
    expect(val).to_equal(-5);
}

TEST_CASE("missing required positional reports <name>") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_req", int>().positional().require();
    Args args{"prog"};
    std::string msg;
    try {
        parser.parse(args.argc(), args.argv());
    } catch (const cli::ParseError& e) {
        msg = e.what();
    }
    expect(msg).to_contain("<ap_pos_req>");
}

TEST_CASE("bare bool flag does not consume a following positional") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_v", bool>();
    parser.add<"ap_pos_file", std::string>().positional();
    Args args{"prog", "--ap_pos_v", "file.txt"};
    parser.parse(args.argc(), args.argv());
    bool verbose = parser.get<"ap_pos_v", bool>();
    std::string file = parser.get<"ap_pos_file", std::string>();
    expect(verbose).to_be_true();
    expect(file).to_equal(std::string{"file.txt"});
}

TEST_CASE("bool flag still takes an explicit literal value") {
    cli::ArgParser parser("prog");
    parser.add<"ap_pos_b", bool>();
    Args args{"prog", "--ap_pos_b", "no"};
    parser.parse(args.argc(), args.argv());
    bool val = parser.get<"ap_pos_b", bool>();
    expect(val).to_be_false();
}

// ─────────────────────────────────────────────────────────────────────────────
// set() by runtime name, registry(), default_val write-through
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("runtime set and registry")

TEST_CASE("set() by runtime name writes the registry") {
    cli::ArgParser parser("prog");
    parser.add<"ap_rset_n", int>().min(0).max(10);
    parser.set(std::string_view{"ap_rset_n"}, 7);
    int val = parser.registry().get<"ap_rset_n", int>();
    expect(val).to_equal(7);
}

TEST_CASE("set() by runtime name validates and rejects unknown names") {
    cli::ArgParser parser("prog");
    parser.add<"ap_rset_v", int>().max(10);
    expect_throws(cli::ParseError, parser.set(std::string_view{"ap_rset_v"}, 11));
    expect_throws(cli::ParseError, parser.set(std::string_view{"ap_rset_missing"}, 1));
}

TEST_CASE("default_val is readable without parse()") {
    cli::ArgParser parser("prog");
    parser.add<"ap_dwt_n", int>().default_val(3);
    int val = parser.registry().get<"ap_dwt_n", int>();
    expect(val).to_equal(3);
}

TEST_CASE("default outside min/max throws on parse") {
    cli::ArgParser parser("prog");
    parser.add<"ap_dbad_n", int>().default_val(50).max(10);
    Args args{"prog"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Choices
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("choices")

enum class ChMode { FAST, EXACT, NONE };

// declaration order differs from the enum's on purpose
static constexpr auto CH_MODES = cli::make_choices<ChMode>({{"none", ChMode::NONE}, {"fast", ChMode::FAST}, {"exact", ChMode::EXACT}});

static_assert(CH_MODES.name(ChMode::FAST) == "fast");
static_assert(CH_MODES.parse("exact") == ChMode::EXACT);

TEST_CASE("choices names() keeps declaration order") {
    const auto names = CH_MODES.names();
    expect(names.size()).to_equal(std::size_t{3});
    expect(names[0] == "none" && names[1] == "fast" && names[2] == "exact").to_be_true();
}

TEST_CASE("choices parse() and name() round-trip") {
    for (const auto& entry : CH_MODES.entries) {
        expect(CH_MODES.parse(entry.name) == entry.value).to_be_true();
        expect(CH_MODES.name(entry.value) == entry.name).to_be_true();
    }
}

TEST_CASE("choices parse() and name() throw on unknown input") {
    expect_throws(cli::ParseError, (void)CH_MODES.parse("bogus"));
    expect_throws(cli::ParseError, (void)CH_MODES.parse(""));
    expect_throws(std::logic_error, (void)CH_MODES.name(static_cast<ChMode>(42)));
}

TEST_CASE("choices drive default_val, allow and conversion") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ch_mode", std::string>().default_val(CH_MODES.name(ChMode::FAST)).allow(CH_MODES.names());
    Args def{"prog"};
    parser.parse(def.argc(), def.argv());
    expect(CH_MODES.parse(parser.get<"ap_ch_mode", std::string>()) == ChMode::FAST).to_be_true();

    Args args{"prog", "--ap_ch_mode", "exact"};
    parser.parse(args.argc(), args.argv());
    expect(CH_MODES.parse(parser.get<"ap_ch_mode", std::string>()) == ChMode::EXACT).to_be_true();
}

TEST_CASE("choices reject a name outside the table") {
    cli::ArgParser parser("prog");
    parser.add<"ap_ch_bad", std::string>().allow(CH_MODES.names());
    Args args{"prog", "--ap_ch_bad", "bogus"};
    expect_throws(cli::ParseError, parser.parse(args.argc(), args.argv()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Groups
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("groups")

// --gr_mode fast|exact|none; [exact] --gr_depth, --gr_user; [exact, gr_user] --gr_tol
static void add_grouped_args(cli::ArgParser& parser) {
    parser.add<"gr_mode", std::string>().default_val(CH_MODES.name(ChMode::FAST)).allow(CH_MODES.names());
    parser.add_group<"gr_mode">("Exact options", CH_MODES, {ChMode::EXACT}, [&] {
        parser.add<"gr_depth", int>().default_val(3);
        parser.add<"gr_user", bool>().default_val(true);
        parser.add_group<"gr_user">("User options", true, [&] { parser.add<"gr_tol", double>().default_val(0.5); });
    });
    parser.add<"gr_after", int>().default_val(1);
}

static auto parse_error(cli::ArgParser& parser, Args args) -> std::string {
    try {
        parser.parse(args.argc(), args.argv());
    } catch (const cli::ParseError& e) {
        return e.what();
    }
    return "";
}

TEST_CASE("active group: defaults and given values are readable") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog", "--gr_depth", "7", "--gr_mode", "exact"})).to_equal(std::string{});
    int depth = parser.get<"gr_depth", int>();
    double tol = parser.get<"gr_tol", double>();
    expect(depth).to_equal(7);
    expect(tol).to_approx_equal(0.5);
}

TEST_CASE("inactive group: no value, reads and set() throw") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog"})).to_equal(std::string{});
    expect(parser.has<"gr_depth">()).to_be_false();
    expect(parser.has<"gr_tol">()).to_be_false();
    expect(parser.has<"gr_after">()).to_be_true();
    expect_throws(std::out_of_range, parser.get<"gr_depth", int>());
    expect_throws(cli::ParseError, parser.set<"gr_depth">(1));
}

TEST_CASE("giving an inactive argument throws, even with its default value") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog", "--gr_depth", "3"})).to_equal(std::string{"--gr_depth needs --gr_mode exact"});
}

TEST_CASE("nested group needs both conditions, the outermost is reported first") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog", "--gr_tol", "1"})).to_equal(std::string{"--gr_tol needs --gr_mode exact"});
    expect(parse_error(parser, {"prog", "--gr_mode", "exact", "--gr_user", "false", "--gr_tol", "1"}))
        .to_equal(std::string{"--gr_tol needs --gr_user true"});
}

TEST_CASE("inner condition off: only the inner group is inactive") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog", "--gr_mode", "exact", "--gr_user", "false"})).to_equal(std::string{});
    expect(parser.has<"gr_depth">()).to_be_true();
    expect(parser.has<"gr_tol">()).to_be_false();
}

TEST_CASE("a second parse reactivates a group") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog"})).to_equal(std::string{});
    expect(parse_error(parser, {"prog", "--gr_mode", "exact"})).to_equal(std::string{});
    int depth = parser.get<"gr_depth", int>();
    expect(depth).to_equal(3);
}

TEST_CASE("inactive argument in the config file throws, unless the CLI activates it") {
    const std::string path = "/tmp/argparser_test_group.toml";
    {
        std::ofstream f(path);
        f << "gr_depth = 9\n";
    }
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    expect(parse_error(parser, {"prog", "--config", path.c_str()})).to_equal(std::string{"--gr_depth needs --gr_mode exact"});
    expect(parse_error(parser, {"prog", "--config", path.c_str(), "--gr_mode", "exact"})).to_equal(std::string{});
    int depth = parser.get<"gr_depth", int>();
    expect(depth).to_equal(9);
}

TEST_CASE("a group keyed on an inactive argument is inactive, without nesting") {
    cli::ArgParser parser("prog");
    parser.add<"gr_k1", bool>().default_val(false);
    parser.add_group<"gr_k1">("One", true, [&] { parser.add<"gr_k2", bool>().default_val(true); });
    parser.add_group<"gr_k2">("Two", true, [&] { parser.add<"gr_k3", int>().default_val(1); });
    expect(parse_error(parser, {"prog", "--gr_k3", "1"})).to_equal(std::string{"--gr_k3 needs --gr_k1 true"});
}

TEST_CASE("group with several values") {
    cli::ArgParser parser("prog");
    parser.add<"gr_n", int>().default_val(0);
    parser.add_group<"gr_n">("Small", {1, 2}, [&] { parser.add<"gr_small", int>().default_val(0); });
    expect(parse_error(parser, {"prog", "--gr_n", "2", "--gr_small", "5"})).to_equal(std::string{});
    expect(parse_error(parser, {"prog", "--gr_n", "3", "--gr_small", "5"})).to_equal(std::string{"--gr_small needs --gr_n 1|2"});
}

TEST_CASE("require() inside a group applies only while it is active") {
    cli::ArgParser parser("prog");
    parser.add<"gr_on", bool>().default_val(false);
    parser.add_group<"gr_on">("On", true, [&] { parser.add<"gr_req", int>().require(); });
    expect(parse_error(parser, {"prog"})).to_equal(std::string{});
    expect(parse_error(parser, {"prog", "--gr_on"})).to_equal(std::string{"required argument missing: --gr_req"});
}

TEST_CASE("add_group rejects an unknown key and an impossible value") {
    cli::ArgParser parser("prog");
    expect_throws(cli::ParseError, parser.add_group<"gr_nokey">("X", true, [] {}));
    parser.add<"gr_pick", std::string>().default_val("a").allow({"a", "b"});
    expect_throws(cli::ParseError, parser.add_group<"gr_pick">("X", "c", [] {}));
}

TEST_CASE("an exception in register_args does not leave the group open") {
    cli::ArgParser parser("prog");
    parser.add<"gr_ex", bool>().default_val(false);
    expect_throws(std::runtime_error, parser.add_group<"gr_ex">("X", true, [] { throw std::runtime_error("boom"); }));
    parser.add<"gr_out", int>().default_val(4);
    expect(parse_error(parser, {"prog", "--gr_out", "5"})).to_equal(std::string{});
}

TEST_CASE("help lists the ungrouped arguments first, then each group") {
    cli::ArgParser parser("prog");
    add_grouped_args(parser);
    const auto help = parser.help_str();
    const auto after = help.find("--gr_after <");
    const auto outer = help.find("Exact options (only with --gr_mode exact):");
    const auto inner = help.find("User options (only with --gr_mode exact, --gr_user true):");
    expect(after < outer && outer < inner && inner != std::string::npos).to_be_true();
}

// ─────────────────────────────────────────────────────────────────────────────
// Path checks
// ─────────────────────────────────────────────────────────────────────────────

TEST_SUITE("path checks")

TEST_CASE("require_exists accepts an existing file and makes it absolute") {
    const auto dir = std::filesystem::temp_directory_path();
    std::ofstream(dir / "argparser_test_file.txt") << "x";
    const auto relative = std::filesystem::relative(dir / "argparser_test_file.txt").string();
    cli::ArgParser parser("prog");
    parser.add<"pa_in", std::string>().require().require_exists();
    expect(parse_error(parser, {"prog", "--pa_in", relative.c_str()})).to_equal(std::string{});
    std::string path = parser.get<"pa_in", std::string>();
    expect(std::filesystem::path(path).is_absolute()).to_be_true();
    expect_throws(cli::ParseError, parser.set<"pa_in">(std::string{"/no/such/file"}));
}

TEST_CASE("require_exists rejects missing files, directories and a required empty path") {
    cli::ArgParser parser("prog");
    parser.add<"pa_miss", std::string>().require().require_exists();
    expect(parse_error(parser, {"prog", "--pa_miss", "/no/such/file"})).to_equal(std::string{"--pa_miss: file '/no/such/file' does not exist"});
    expect(parse_error(parser, {"prog", "--pa_miss", "/"}).empty()).to_be_false();
    expect(parse_error(parser, {"prog", "--pa_miss", ""})).to_equal(std::string{"--pa_miss: empty path"});
}

TEST_CASE("require_parent checks only the directory, empty means none") {
    cli::ArgParser parser("prog");
    parser.add<"pa_out", std::string>().default_val("").require_parent();
    expect(parse_error(parser, {"prog"})).to_equal(std::string{});
    std::string path = parser.get<"pa_out", std::string>();
    expect(path.empty()).to_be_true();
    expect(parse_error(parser, {"prog", "--pa_out", "/tmp/argparser_not_created"})).to_equal(std::string{});
    expect(parse_error(parser, {"prog", "--pa_out", "/no/such/out"})).to_equal(std::string{"--pa_out: directory '/no/such' does not exist"});
}

TEST_CASE("an overridden default path is not checked") {
    cli::ArgParser parser("prog");
    parser.add<"pa_def", std::string>().default_val("/no/such/file").require_exists();
    expect(parse_error(parser, {"prog", "--pa_def", ""})).to_equal(std::string{});
    expect(parse_error(parser, {"prog"}).empty()).to_be_false();
}

TEST_CASE("path checks are skipped in an inactive group") {
    cli::ArgParser parser("prog");
    parser.add<"pa_on", bool>().default_val(false);
    parser.add_group<"pa_on">("On", true, [&] { parser.add<"pa_grp", std::string>().default_val("/no/such/file").require_exists(); });
    expect(parse_error(parser, {"prog"})).to_equal(std::string{});
    expect(parse_error(parser, {"prog", "--pa_on"}).empty()).to_be_false();
}

TEST_CASE("path checks apply only to string arguments") {
    cli::ArgParser parser("prog");
    expect_throws(cli::ParseError, parser.add<"pa_int", int>().require_exists());
    expect_throws(cli::ParseError, parser.add<"pa_dbl", double>().require_parent());
}
