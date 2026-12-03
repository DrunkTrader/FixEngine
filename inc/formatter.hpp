#pragma once

#include <string>
#include <string_view>

#include "storage.hpp"
#include "validator.hpp"

namespace fix {

// Human-readable rendering of FIX messages and validation results, for
// logging and debugging. This is not part of the parsing hot path: it
// allocates freely and is meant to be called off the critical path.

struct FormattedMessage {
    std::string header;
    std::string body;
    std::string trailer;
    std::string summary;
};

class Formatter {
public:
    using Result = ValidationResult<Validator::max_errors>;

    // Fields are listed in wire order, split into header, body and trailer.
    [[nodiscard]] FormattedMessage format(
        const FixMessage<>& message) const;

    [[nodiscard]] std::string formatValidationResult(
        const Result& result,
        std::string_view raw_message = {}) const;

    // Table of tag, name, type and value.
    [[nodiscard]] std::string formatDetailed(
        const FixMessage<>& message) const;

    // Single line: "8=FIX.4.4|9=65|35=A|...".
    [[nodiscard]] std::string toReadableString(
        const FixMessage<>& message) const;

    // Lookups. Unknown values return "Unknown". The tag table covers the
    // common FIX 4.2/4.4 session and order fields, not the whole dictionary.
    [[nodiscard]] static std::string_view tagName(Tag tag) noexcept;
    [[nodiscard]] static std::string_view tagType(Tag tag) noexcept;
    [[nodiscard]] static std::string_view messageTypeName(
        std::string_view msg_type) noexcept;
    [[nodiscard]] static std::string_view errorText(
        ValidationErrorCode code) noexcept;

    [[nodiscard]] static bool isHeaderTag(Tag tag) noexcept;
    [[nodiscard]] static bool isTrailerTag(Tag tag) noexcept;
};

} // namespace fix
