#include "curl/CurlListingParser.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

// The first byte chooses the parser: '0' MLSD, '1' LIST or '2' MLST.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    using openscp::curlparser::ListingParseStatus;
    if (size == 0)
        return 0;

    const std::string payload(reinterpret_cast<const char *>(data + 1),
                              size - 1);
    if (data[0] % 3 == 2) {
        openscp::FileInfo entry;
        (void)openscp::curlparser::parseFtpMlstReply(payload, entry);
        return 0;
    }

    std::vector<openscp::FileInfo> entries;
    openscp::curlparser::ListingParserLimits limits;
    limits.maxEntries = 1'024;
    limits.maxNameBytes = 64 * 1'024;
    const ListingParseStatus status =
        data[0] % 3 == 0
            ? openscp::curlparser::parseFtpMlsdListing(payload, entries, limits)
            : openscp::curlparser::parseFtpListListing(payload, entries,
                                                       limits);
    // A listing that fails gives nothing, so that no caller takes a part of a
    // folder for all of it.
    if ((status != ListingParseStatus::Success && !entries.empty()) ||
        entries.size() > limits.maxEntries)
        std::abort();
    return 0;
}
