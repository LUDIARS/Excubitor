// Domain: intrusion
// data/intrusion.sqlite (src/intrusion/store.ts), the file the Node version keeps too: the one incident, whether this process
// ended cleanly, and how the tunnels were before they were closed. Nothing here ever deletes an incident.
#pragma once

#include "db/shared_database.hpp"

#include <lapilli/json.hpp>

#include <memory>
#include <optional>
#include <string>

namespace excubitor::intrusion {

struct Incident {
    std::string id;
    std::string site;
    std::string service;
    std::string reason;
    long long at = 0;
    /** pending, confirmed or failed */
    std::string containment = "pending";
    /** pending or sent */
    std::string notification = "pending";
    /** The containment the last message told. */
    std::optional<std::string> notified_containment;
    bool persistence_failed = false;

    [[nodiscard]] lapilli::Json to_json() const;
    /** Throws std::runtime_error: a row that cannot be read must not look like no incident. */
    static Incident from_json(const lapilli::Json& value);
};

class IntrusionStore {
public:
    /** Makes the folder and the tables. Throws. */
    explicit IntrusionStore(const std::string& path);

    [[nodiscard]] std::optional<Incident> read();
    void save(const Incident& incident);
    /** The last process did not say that it ended. */
    [[nodiscard]] bool was_running();
    void mark_running(bool running);
    /** The first one of a tunnel stays: a later one would hold the closed rules. */
    void save_tunnel(const std::string& id, const lapilli::Json& config);

private:
    std::unique_ptr<db::SharedDatabase> database_;
};

} // namespace excubitor::intrusion
