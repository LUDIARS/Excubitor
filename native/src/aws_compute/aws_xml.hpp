// Domain: compute
// The XML that EC2 and STS answer with (src/aws-compute/aws-xml.ts): elements, attributes that are skipped, text, the
// five entities. A DOCTYPE, comments, other entities or anything unbalanced is refused.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace excubitor::aws_compute {

struct XmlElement {
    /** Without its prefix. */
    std::string name;
    std::vector<XmlElement> children;
    std::string value;
};

/** Throws std::runtime_error. */
XmlElement parse_aws_xml(const std::string& body);

/** The first child of that name; null for null. */
const XmlElement* child(const XmlElement* element, const std::string& name);
/** Its text, trimmed. */
std::optional<std::string> value(const XmlElement* element, const std::string& name);
/** The <item>s inside it. */
std::vector<const XmlElement*> items(const XmlElement* element, const std::string& name);

} // namespace excubitor::aws_compute
