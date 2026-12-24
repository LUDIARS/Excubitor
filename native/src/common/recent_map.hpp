// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// A map that remembers in which order its entries were last touched and lets go of the oldest ones (what the Node code
// does with Map: delete, set, and dropping keys().next()).
#pragma once

#include <cstddef>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>

namespace excubitor {

template <typename Value>
class RecentMap {
public:
    using Entry = std::pair<std::string, Value>;

    /** Null when there is none. The entry keeps its place. */
    [[nodiscard]] Value* find(const std::string& key) {
        const auto found = index_.find(key);
        return found == index_.end() ? nullptr : &found->second->second;
    }
    [[nodiscard]] const Value* find(const std::string& key) const {
        const auto found = index_.find(key);
        return found == index_.end() ? nullptr : &found->second->second;
    }
    /** Puts the value in as the newest entry. */
    Value& put(const std::string& key, Value value) {
        const auto found = index_.find(key);
        if (found == index_.end()) {
            entries_.emplace_back(key, std::move(value));
            index_[key] = std::prev(entries_.end());
        } else {
            found->second->second = std::move(value);
            entries_.splice(entries_.end(), entries_, found->second);
        }
        return entries_.back().second;
    }
    void keep_newest(std::size_t most) {
        while (entries_.size() > most) {
            index_.erase(entries_.front().first);
            entries_.pop_front();
        }
    }
    [[nodiscard]] std::size_t size() const { return entries_.size(); }
    /** Oldest first. */
    [[nodiscard]] const std::list<Entry>& entries() const { return entries_; }
    [[nodiscard]] std::list<Entry>& entries() { return entries_; }

private:
    std::list<Entry> entries_;
    std::unordered_map<std::string, typename std::list<Entry>::iterator> index_;
};

} // namespace excubitor
