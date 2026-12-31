#include "curl/CurlListingParser.hpp"
#include "openscp/RemotePath.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

// A first line that is not XML is the base path of the server.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    using openscp::curlparser::ListingParseStatus;
    std::string payload(reinterpret_cast<const char *>(data), size);
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::WebDav;
    options.webdav_base_path = "/";
    const std::size_t lineEnd = payload.find('\n');
    if (lineEnd != std::string::npos && payload.front() != '<') {
        options.webdav_base_path = payload.substr(0, lineEnd);
        payload.erase(0, lineEnd + 1);
    }

    std::vector<openscp::curlparser::WebDavResource> resources;
    std::string error;
    openscp::curlparser::ListingParserLimits limits;
    limits.maxEntries = 1'024;
    limits.maxNameBytes = 64 * 1'024;
    limits.maxXmlNestingDepth = 32;
    limits.maxXmlBytes = 64 * 1'024;
    limits.maxXmlNodes = 4'096;
    limits.maxXmlAttributesPerElement = 16;
    const ListingParseStatus status =
        openscp::curlparser::parseWebDavPropfindResponse(
            options, payload, resources, error, limits);
    // A listing that fails gives nothing, so that no caller takes a part of a
    // folder for all of it, and no path climbs with "..".
    if ((status != ListingParseStatus::Success && !resources.empty()) ||
        resources.size() > limits.maxEntries)
        std::abort();
    for (const auto &resource : resources) {
        if (openscp::normalizeRemotePath(resource.path) != resource.path)
            std::abort();
    }
    return 0;
}
