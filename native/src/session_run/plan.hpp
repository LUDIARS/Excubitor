// Domain: session-run
// What one attempt may run (spec/feature/session-runner.md): the order handed over on stdin, this PC's own list of products
// (runner.json), and the argument list made of both. Nothing here starts or asks anything.
// The order names a product; it never brings a command, a path or an argument of its own.
#pragma once

#include <lapilli/json.hpp>
#include <lapilli/process.hpp>

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::session_run {

/** The message names the field, never its value. */
class PlanError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Order {
    std::string attempt_id;
    std::string ledger_epoch;
    std::string service;
    std::string operation;
    std::string profile;
    std::string target;
};

struct HealthCheck {
    /** http://127.0.0.1:<port>/... only. */
    std::string url;
    std::chrono::seconds every{15};
};

/** Nexus keeps what the product's development tools were allowed and denied; it is told when a workflow step's records are complete. */
struct HarnessClose {
    /** Absolute: the `nexus` program, and the folder where it keeps the records. */
    std::string nexus;
    std::string store;
};

struct ProductEntry {
    std::string service;
    std::string operation;
    std::string profile;
    /** Absolute; not a script that a shell would have to read. */
    std::string executable;
    /** `{input.<name>}` is replaced by the value of that name, `{input.<name>?}` by nothing when it was not given. */
    std::vector<std::string> args;
    std::string cwd;
    /** Added to the few names every product gets (product_env). */
    lapilli::process::EnvList env;
    /** Names taken over from the runner's own environment. */
    std::vector<std::string> pass_env;
    /** What this place claims to be able to do; the executable's hash is added by the runner itself. */
    std::map<std::string, std::string> describe;
    std::optional<HealthCheck> health;
    /** Each attempt gets a new folder in here for what the product makes; `{filesDir}` in the arguments. Empty: it makes no files. */
    std::string files_dir;
    /** Long texts of the input do not fit an argument: `{inputFile.<name>}` is the path of a file in here with the value of that name. */
    std::string input_dir;
    std::optional<HarnessClose> harness_close;
};

/** The repository whose branches carry the asks and the answers of a cloud session. */
struct RunBranch {
    /** The clone that the session was given, absolute. */
    std::string repository;
    std::string remote = "origin";
    /** Every report is a commit; the ledger waits five minutes for one. */
    std::chrono::seconds report_every{60};
};

struct Config {
    /** Where the ledger is asked: the worker Cc's own endpoint on this PC (a socket's path or \\.\pipe\name), or a Cc at http:// on
        this PC or https://, or the branches of a repository. Exactly one of the three is set. */
    std::string worker_endpoint;
    std::string cc_url;
    std::optional<RunBranch> run_branch;
    std::vector<ProductEntry> products;
    /** The products' own output goes here, one file for each attempt. Empty: it is thrown away. */
    std::string log_dir;
};

Config parse_config(std::string_view text);
Order parse_order(std::string_view text);

/** Null when this PC has no such product. */
const ProductEntry* find_product(const Config& config, const Order& order);

/** Writes one long text of the input to a file that only this attempt uses, and gives its path. */
using KeepText = std::function<std::string(const std::string& name, const std::string& text)>;

/** The arguments with the input and this attempt's folder in place. Every given input must be used, and every named one given. */
std::vector<std::string> make_arguments(const ProductEntry& product, const lapilli::Json& input, const std::string& files_dir = {}, const KeepText& keep_text = {});

/** All of the product's environment: what the system needs, what the entry names, and nothing else of the runner's. */
lapilli::process::EnvList product_env(const ProductEntry& product, const lapilli::process::EnvList& own);

} // namespace excubitor::session_run
