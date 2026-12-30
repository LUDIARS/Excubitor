// Domain: update
// How far an update, a deployment or another operation is, told while it runs: which unit it is at
// (spec/interface/operations.md 「操作ごとの単位」), each step's outcome, and what the unit found. Whoever does not follow
// it passes none().
#pragma once

#include "update/steps.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::update {

/** A service to start, stop or restart. */
struct Control {
    std::string code;
    /** start, stop or restart */
    std::string action;
    std::string actor;
    /** The checkout was just built. */
    bool built = false;
};

/** Thread-safety: none needed: one operation tells its own, from the thread that does it. */
class Progress {
public:
    virtual ~Progress() = default;
    /** The work is at `unit` now, so the ones before it went well. One that was left is not gone back to. */
    virtual void enter(const std::string& unit) { (void)unit; }
    /** What the unit under way found out. */
    virtual void result(const std::string& key, Json value) { (void)key, (void)value; }
    /** A step of the unit under way ended; one that failed ends the operation. */
    virtual void step(const StepResult& step) { (void)step; }
    /** One of several like things inside the unit under way starts; whether it goes well does not decide about the unit. */
    virtual void begin_part(const std::string& name, const std::string& key) { (void)name, (void)key; }
    /** It ended; `problem` is empty when it went well. */
    virtual void end_part(const Json& result, const std::string& problem) { (void)result, (void)problem; }
    /** Does it as part of the unit under way. Nullopt: the caller asks the supervisor itself. */
    virtual std::optional<StepResult> control(const Control& control) {
        (void)control;
        return std::nullopt;
    }

    /** Follows nothing. */
    static Progress& none();
};

} // namespace excubitor::update
