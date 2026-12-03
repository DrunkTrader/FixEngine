#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "storage.hpp"

namespace fix {

enum class ValidationErrorCode : std::uint8_t {
    None,

    MissingBeginString,
    MissingBodyLength,
    MissingMsgType,
    MissingSenderCompId,
    MissingTargetCompId,
    MissingMsgSeqNum,
    MissingSendingTime,

    MissingBodyTag,
    UnknownMessageType,

    MissingChecksum,
    InvalidChecksum,
    ChecksumMismatch,

    // Added after the original set so existing values stay stable.
    InvalidBodyLength,
    BodyLengthMismatch,
    DuplicateTag
};

struct ValidationError {
    ValidationErrorCode code{ValidationErrorCode::None};
    Tag tag{0};

    // Byte offset into the raw message of the offending field, when known.
    std::uint32_t position{0};

    // Offending field value. Views into the raw message buffer, so it is
    // only valid while that buffer is.
    std::string_view value{};

    [[nodiscard]] constexpr bool valid() const noexcept {
        return code != ValidationErrorCode::None;
    }
};

template <std::size_t MaxErrors = 16>
struct ValidationResult {
    std::array<ValidationError, MaxErrors> errors{};
    std::uint8_t count{0};

    [[nodiscard]] constexpr bool ok() const noexcept {
        return count == 0;
    }

    [[nodiscard]] constexpr std::size_t size() const noexcept {
        return count;
    }

    constexpr bool add(
        ValidationErrorCode code,
        Tag tag = 0,
        std::uint32_t position = 0,
        std::string_view value = {}) noexcept {

        if (count >= MaxErrors) {
            return false;
        }

        errors[count++] = ValidationError{
            .code = code,
            .tag = tag,
            .position = position,
            .value = value
        };

        return true;
    }

    [[nodiscard]] constexpr const ValidationError* begin() const noexcept {
        return errors.data();
    }

    [[nodiscard]] constexpr const ValidationError* end() const noexcept {
        return errors.data() + count;
    }
};

struct ValidatorOptions {
    // FIX BodyLength (tag 9) must equal the byte count from the SOH after
    // tag 9 up to and including the SOH before tag 10.
    bool check_body_length{true};

    // FIX forbids a tag appearing twice outside repeating groups. Repeating
    // groups are not supported by this validator, so any repeat is flagged.
    bool check_duplicate_tags{true};
};

class Validator {
public:
    static constexpr std::size_t max_errors = 16;

    constexpr Validator() noexcept = default;

    explicit constexpr Validator(ValidatorOptions options) noexcept
        : options_(options) {}

    [[nodiscard]] ValidationResult<max_errors> validate(
        std::string_view raw_message,
        const FixMessage<>& message) const noexcept;

private:
    static void validate_header(
        const FixMessage<>& message,
        ValidationResult<max_errors>& result) noexcept;

    static void validate_body(
        const FixMessage<>& message,
        ValidationResult<max_errors>& result) noexcept;

    static void validate_body_length(
        std::string_view raw_message,
        const FixMessage<>& message,
        ValidationResult<max_errors>& result) noexcept;

    static void validate_duplicates(
        const FixMessage<>& message,
        ValidationResult<max_errors>& result) noexcept;

    // Offset of the first field whose text starts with `prefix` (e.g. "10=")
    // at a real field boundary (start of message, or right after an SOH).
    [[nodiscard]] static std::size_t find_field_start(
        std::string_view raw_message,
        std::string_view prefix) noexcept;

    ValidatorOptions options_{};

    static void validate_checksum(
        std::string_view raw_message,
        const FixMessage<>& message,
        ValidationResult<max_errors>& result) noexcept;

    [[nodiscard]] static std::uint32_t compute_checksum(
        std::string_view raw_message) noexcept;

    [[nodiscard]] static bool parse_uint(
        std::string_view value,
        std::uint32_t& result) noexcept;
};

} // namespace fix