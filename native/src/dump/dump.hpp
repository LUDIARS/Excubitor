// Domain: test-environment
// The native side of scripts/native/dump.ts: the same documents, built by the C++ port, so that
// tests/parity/common-parity.mjs can compare them with what the Node version computes.
//   catalog  {fragment_files, catalog}
//   env      {services: {code: {ok, names, sha256} | {ok: false, error}}} or {skipped}
// Like the Node dump, it only reads: the env dump refuses to run when a key would have to be
// created or when the Vault comes from a source peer.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::dump {

using Json = lapilli::Json;

struct DumpContext {
    const env::Reader* env = &env::process_reader();
    /** The Excubitor checkout (cwd of the service): ARS_ROOT and excubitor.config.yaml follow it. */
    std::string cwd;
    /** Problems worth a line on stderr. */
    std::vector<std::string> warnings;
};

Json dump_catalog(DumpContext& context);

/** `codes` empty: every catalog service. */
Json dump_env(DumpContext& context, const std::vector<std::string>& codes = {});

} // namespace excubitor::dump
