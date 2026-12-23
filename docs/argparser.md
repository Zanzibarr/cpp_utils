# argparser

> All symbols below live in `namespace utilz`; examples assume `using namespace utilz;`.

**File:** [`argparser/argparser.hxx`](../argparser/argparser.hxx)
**Dependencies:** [parameters](parameters.md) → [ct_string](ct_string.md)
**Benchmarks:** [argparser/BENCHMARKS.md](../argparser/BENCHMARKS.md)

CLI argument parser with a fluent builder API, auto-generated help, optional TOML config file overlay, type validation, and range/choice constraints. Parsed values are stored in an underlying `ParameterRegistry` for O(1) access.

## Registering Arguments

```cpp
ArgParser parser;

parser.add<"name", Type>()
    .shorthand('n')           // -n short form
    .description("help text")
    .default_val(value)       // used if not provided
    .require()                // error if not provided and no default
    .min(0)                   // int range check
    .max(100)
    .allow({"adam", "sgd"})   // restrict to known values
    .positional(true)         // filled from a bare token, in registration order
    .require_exists()         // string only: path of an existing file
    .require_parent();        // string only: path in an existing directory
```

**Supported types:** `int`, `double`, `bool`, `std::string`

## Parsing

```cpp
// Parse and exit on error
parser.parse(argc, argv);

// Parse and run a callback after validation
parser.parse(argc, argv, [&]() {
    // post-parse validation
});

// Helper that returns bool instead of throwing
if (!argparser_parse(parser, argc, argv)) return 1;
```

## Reading Values

```cpp
int   bs  = parser.get<"batch_size",   int>();
double lr  = parser.get<"learning_rate", double>();
bool  shuf = parser.get<"shuffle",       bool>();
std::string opt = parser.get<"optimizer", std::string>();

if (parser.has<"dropout">()) { ... }
```

`allow` also takes an existing range (array, vector, span, ...), appended to the choices: `.allow(known_optimizers)`.

It also takes a lambda/invocable:

```cpp
.allow([] { return load_known_optimizers(); })        // generator: range of values, evaluated once, listed in --help
.allow([](const std::string& v) { return v.starts_with("opt_"); })  // predicate f(T)->bool, checked on every value, not in --help
```

A generator is `f()` returning a range; a predicate is `f(T)->bool` with `T` the argument type (`int`, `double`, `bool`, `std::string`). Choices and predicate combine. Use an explicitly typed parameter (`int`, `const std::string&`, ...); generic `auto` lambdas fail to compile unless valid for every value type. A callable matching neither throws `ParseError`; a rejected value throws `ParseError` ("rejected by allow() predicate").

Values can be set from code, bypassing the CLI (`min`/`max`/`allow` and the path checks still apply; throws `ParseError` if unregistered or inactive). Call `set` from the `parse()` callback, to normalise or validate, or after `parse()`. A `set` before `parse()` is lost: parsing resets every argument to its default or CLI/config value.

```cpp
parser.set<"batch_size">(64);          // name known at compile time
parser.set("batch_size", 64);          // runtime name
```

`default_val()` writes the default through to the registry immediately, so it is readable without calling `parse()`. `help_requested(argc, argv)` tells whether `--help`/`-h` appears as an option, without parsing. `registry()` returns a `const ParameterRegistry&` without copying.

Values can also be read through the underlying registry:

```cpp
ParameterRegistry& params = parser.parameters();
```

## Enum choices

`Choices` maps CLI names to enum values, so the allowed names and the string → enum conversion come from one table:

```cpp
enum class Mode { FAST, EXACT };
static constexpr auto MODES = cli::make_choices<Mode>({{"fast", Mode::FAST}, {"exact", Mode::EXACT}});

parser.add<"mode", std::string>().default_val(MODES.name(Mode::FAST)).allow(MODES.names());
Mode mode = MODES.parse(parser.get<"mode", std::string>());
```

| Member | Description |
|--------|-------------|
| `names()` | Names in declaration order, for `allow()` |
| `parse(name)` | Name → value; throws `ParseError` if unknown |
| `name(value)` | Value → name; throws `std::logic_error` if not in the table (compile error in constant expressions) |

Empty names and duplicate names or values are compile errors. An enum value missing from the table is not detected: it is just not selectable. The argument itself stays a `std::string`.

## Groups of arguments

`add_group<Key>` registers arguments that are active only while `--Key` has a given value. Everything added inside the callback belongs to the group, so a new argument is covered without writing a check. Groups nest: the inner one needs both conditions.

```cpp
parser.add_group<"mode">("Exact search", MODES, {Mode::EXACT}, [&] {
    parser.add<"depth", int>().default_val(3);
    parser.add<"cuts", bool>().default_val(true);

    parser.add_group<"cuts">("Cuts", true, [&] {
        parser.add<"cut_tol", double>().default_val(0.5);
    });
});
```

| Form | Active when `--Key` is |
|------|------------------------|
| `add_group<Key>(title, value, fn)` | `value` |
| `add_group<Key>(title, {a, b}, fn)` | one of the values |
| `add_group<Key>(title, choices, {E::A, E::B}, fn)` | the name of one of the enum values |

`Key` must be registered before the group; an unknown key, or a value it cannot have, throws `ParseError`.

An inactive argument:
- throws `ParseError` if given, on the command line or in the TOML file: `--depth needs --mode exact`
- has no value, not even its default: `has()` is false, `get()` throws `std::out_of_range` (naming the unmet condition), `set()` throws `ParseError`
- is not subject to `require()` or to the path checks

Activity is decided by `parse()`: changing `Key` later with `set()` does not update it. For rules between arguments that are not of the form "B needs A = value", use the `parse()` callback.

## Path arguments

```cpp
parser.add<"input", std::string>().require().require_exists();         // an existing regular file
parser.add<"output", std::string>().default_val("").require_parent();  // its directory must exist
```

Both store the path as absolute and normalised, and throw `ParseError` if the check fails (or, at registration, if the argument is not a string). They are checked on the final value, after defaults, TOML and CLI are merged, and on `set()`. An empty path means "none" and is accepted, unless the argument is `require()`d.

## TOML Config Overlay

Pass `--config path.toml` on the command line to load a config file. The built-in TOML parser handles flat `key = value` pairs; `[table]` headers are ignored.

**Precedence:** defaults < TOML values < explicit CLI flags

```toml
# config.toml
batch_size = 64
optimizer = "sgd"
```

## Auto-generated Help

The usage line lists required non-positional options (`--name <type>`) followed by `[options]` and positionals.

`--help` / `-h` prints a formatted table of all arguments with their types, defaults, and descriptions, then exits. Arguments outside any group come first, then one section per group: `Cuts (only with --mode exact, --cuts true):`.

`print_help()` prints the same table on demand; `help_str()` returns it as a string (e.g. to route it through a logger).

## Error Handling

Parse rules: a bare bool flag means `true` (the next token is its value only if it is `true/1/yes/false/0/no`); `-5` is a negative number, not a flag, unless `-5` is a registered shorthand; trailing garbage (`4x`) in a number is rejected; `nan` is rejected for a `double` with `min` or `max`; a duplicate shorthand throws; in TOML files unknown keys, duplicate keys and lines without `=` throw `ParseError`.

`parser.parse()` throws `ArgParser::ParseError` on unknown flags, inactive arguments, type errors, or constraint violations. Use `argparser_parse()` to convert this to a `bool` return with a printed error message.

## Example

```cpp
#include "argparser.hxx"

int main(int argc, char* argv[]) {
    ArgParser parser;

    parser.add<"epochs", int>()
        .shorthand('e')
        .description("number of training epochs")
        .default_val(10)
        .min(1).max(1000);

    parser.add<"lr", double>()
        .description("learning rate")
        .default_val(0.001);

    parser.add<"optimizer", std::string>()
        .shorthand('o')
        .description("optimizer to use")
        .default_val("adam")
        .allow({"adam", "sgd", "rmsprop"});

    parser.add<"verbose", bool>()
        .shorthand('v')
        .description("enable verbose output")
        .default_val(false);

    if (!argparser_parse(parser, argc, argv)) return 1;

    int    epochs = parser.get<"epochs",    int>();
    double lr     = parser.get<"lr",        double>();
    auto   opt    = parser.get<"optimizer", std::string>();
    bool   verb   = parser.get<"verbose",   bool>();
}
```

```
$ ./train --epochs 50 -o sgd --lr 0.01
$ ./train --config config.toml -v
$ ./train --help
```
