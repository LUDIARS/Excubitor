// Domain: federation
// @spec Revisor の OS 別ビルド依頼
#include "revisor_build/exchange.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "operations/request.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <filesystem>

namespace excubitor::revisor_build {
namespace {

namespace stdfs = std::filesystem;
using node_path::join;

stdfs::path path_of(const std::string& text) { return lapilli::fs::from_utf8(text); }

std::string real_path(const std::string& path) {
    std::error_code ec;
    const auto real = stdfs::canonical(path_of(path), ec);
    if (ec == std::errc::no_such_file_or_directory) throw BuildFileMissing("build_request_or_input_missing");
    if (ec) throw BuildError("build_file_unreadable");
    return node_path::resolve(lapilli::fs::to_utf8(real));
}

bool is_input(const BuildInput& entry, const std::string& bytes) { return bytes.size() == entry.size && lapilli::crypto::sha256_hex(bytes) == entry.sha256; }

} // namespace

std::unique_ptr<TempFolder> private_directory(const std::string& root) {
    if (!node_path::is_absolute(root)) throw BuildError("build_path_must_be_absolute");
    std::error_code ec;
    if (stdfs::create_directories(path_of(root), ec)) stdfs::permissions(path_of(root), stdfs::perms::owner_all, ec);
    return std::make_unique<TempFolder>("build-", root);
}

std::string read_build_file(const std::string& path, std::size_t limit) {
    std::error_code ec;
    const auto status = stdfs::symlink_status(path_of(path), ec);
    if (status.type() == stdfs::file_type::not_found) throw BuildFileMissing("build_request_or_input_missing");
    if (status.type() != stdfs::file_type::regular) throw BuildError("invalid_build_file");
    const auto file = lapilli::fs::read_file(path_of(path), limit);
    if (file.status == lapilli::fs::ReadStatus::missing) throw BuildFileMissing("build_request_or_input_missing");
    if (file.status != lapilli::fs::ReadStatus::ok) throw BuildError("invalid_build_file");
    return file.bytes;
}

Json read_build_json(const std::string& path, std::size_t limit) {
    auto document = lapilli::json::try_parse(read_build_file(path, limit));
    if (!document) throw BuildShapeError("invalid_build_json");
    return std::move(*document);
}

Json read_outbox(const std::string& exchange, const BuildRequest& request, const Json& raw, const std::string& digest) {
    check_manifest(request);
    const std::string outbox = real_path(join(exchange, "outbox"));
    const std::string root = real_path(join(join(outbox, request.id), "inputs"));
    if (root != join(join(outbox, request.id), "inputs")) throw BuildError("invalid_build_input_root");
    Json files = Json::array();
    for (const auto& entry : request.inputs) {
        const std::string path = join(root, entry.path);
        // A link anywhere on the way would bring a file Revisor did not mean.
        if (real_path(path) != path) throw BuildError("invalid_build_input_path");
        const std::string bytes = read_build_file(path, entry.size);
        if (!is_input(entry, bytes)) throw BuildError("build_input_mismatch");
        files.push_back(lapilli::crypto::base64_encode(bytes));
    }
    return Json{{"request", raw}, {"digest", digest}, {"files", std::move(files)}};
}

std::string decode_bytes(const std::string& encoded, std::size_t limit) {
    if (encoded.size() > (limit + 2) / 3 * 4) throw BuildError("build_file_too_large");
    auto bytes = lapilli::crypto::base64_decode(encoded);
    if (!bytes || bytes->size() > limit) throw BuildError("invalid_build_file_encoding");
    return std::move(*bytes);
}

std::unique_ptr<TempFolder> stage_build(const std::string& root, const BuildRequest& request, const Json& payload) {
    check_manifest(request);
    const Json& files = fields::list(payload, "files");
    if (request.inputs.size() != files.size()) throw BuildError("invalid_build_inputs");
    auto folder = private_directory(root);
    const std::string inputs = folder->file("inputs");
    std::size_t index = 0;
    for (const auto& entry : request.inputs) {
        const Json& encoded = files[index++];
        if (!encoded.is_string()) throw BuildError("invalid_build_inputs");
        const std::string bytes = decode_bytes(encoded.get<std::string>(), entry.size);
        if (!is_input(entry, bytes)) throw BuildError("build_input_mismatch");
        write_new_file(join(inputs, entry.path), bytes);
    }
    write_new_file(folder->file("request.json"), lapilli::json::stringify(payload["request"]));
    return folder;
}

std::optional<Receipt> read_receipt(const std::string& exchange, const std::string& request_id) {
    try {
        const Json document = read_build_json(join(join(exchange, "dispatch"), request_id + ".json"), 64 * 1024);
        const Receipt receipt{fields::text_or_empty(document, "peerId"), fields::text_or_empty(document, "digest")};
        if (receipt.peer_id.empty() || !operations::is_sha256(receipt.digest)) throw BuildShapeError("invalid_build_receipt");
        return receipt;
    } catch (const BuildFileMissing&) {
        return std::nullopt;
    }
}

bool claim_dispatch(const std::string& exchange, const std::string& request_id, const Receipt& receipt) {
    const std::string root = join(exchange, "dispatch");
    const auto folder = private_directory(root);
    const std::string file = folder->file("receipt.json");
    // Whole or not at all, and never in place of an earlier one: a hard link does both.
    lapilli::fs::write_file_atomic(path_of(file), lapilli::json::stringify(Json{{"peerId", receipt.peer_id}, {"digest", receipt.digest}}));
    std::error_code ec;
    stdfs::create_hard_link(path_of(file), path_of(join(root, request_id + ".json")), ec);
    if (ec == std::errc::file_exists) return false;
    if (ec) throw BuildError("build_receipt_not_written");
    return true;
}

Json read_build_result(const std::string& directory) {
    Json out = Json::object();
    out["result"] = read_build_json(join(directory, "result.json"), 256 * 1024);
    out["log"] = lapilli::crypto::base64_encode(read_build_file(join(directory, "build.log"), kMaxLogBytes));
    return out;
}

void write_new_file(const std::string& path, std::string_view bytes) {
    if (!create_private_file(path, bytes)) throw BuildError("build_file_exists");
}

} // namespace excubitor::revisor_build
