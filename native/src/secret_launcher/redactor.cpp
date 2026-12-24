// Domain: secret-launcher
// @spec native exe へ秘密を渡す起動ラッパー
#include "secret_launcher/redactor.hpp"

#include <algorithm>

namespace excubitor::secret_launcher {

Redactor::Redactor(std::vector<std::string> secrets) : values_(std::move(secrets)) {
    std::erase_if(values_, [](const std::string& value) { return value.empty(); });
    std::sort(values_.begin(), values_.end(), [](const std::string& a, const std::string& b) { return a.size() != b.size() ? a.size() > b.size() : a < b; });
    values_.erase(std::unique(values_.begin(), values_.end()), values_.end());
}

std::string Redactor::redact(std::string text) const {
    const std::string_view mask = kRedacted;
    for (const auto& value : values_) {
        for (std::size_t at = text.find(value); at != std::string::npos; at = text.find(value, at + mask.size())) text.replace(at, value.size(), mask);
    }
    return text;
}

std::size_t Redactor::pending_tail(std::string_view text) const {
    const std::size_t longest = values_.empty() ? 0 : values_.front().size() - 1;
    for (std::size_t size = std::min(longest, text.size()); size > 0; --size) {
        const std::string_view tail = text.substr(text.size() - size);
        if (std::any_of(values_.begin(), values_.end(), [tail](const std::string& value) { return value.starts_with(tail); })) return size;
    }
    return 0;
}

std::string Redactor::Stream::take(std::string_view bytes) {
    std::string text = owner_->redact(carry_ + std::string(bytes));
    const std::size_t keep = owner_->pending_tail(text);
    carry_ = text.substr(text.size() - keep);
    text.resize(text.size() - keep);
    return text;
}

std::string Redactor::Stream::end() {
    std::string rest = owner_->redact(std::move(carry_));
    carry_.clear();
    return rest;
}

} // namespace excubitor::secret_launcher
