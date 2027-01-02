// Domain: shared-primitives
// Buffer.from(text, 'base64'): Node's lenient decoder. It accepts both alphabets (+/ and -_),
// skips characters outside them (whitespace included), stops at the first '=' and drops an
// incomplete last quantum's spare bits. The files the Node version wrote are decoded the way it
// reads them back; Lapilli's strict decoder would refuse some of what Node accepts.
#pragma once

#include <string>
#include <string_view>

namespace excubitor::node_base64 {

std::string decode(std::string_view text);

} // namespace excubitor::node_base64
