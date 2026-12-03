#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "parser.hpp"
#include "validator.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }

    std::cerr << "FAIL: " << file << ':' << line << " -> " << expression << '\n';
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

constexpr char SOH = '\x01';

// Builds a wire-format message with a correctly measured BodyLength and a
// correct CheckSum. `body` holds fields from tag 35 onward, each already
// terminated by SOH.
//
// Overrides let a test deliberately break one thing.
struct Overrides {
    std::string_view body_length{};  // empty => compute
    std::string_view checksum{};     // empty => compute
};

[[nodiscard]] std::string build(const std::string& body, Overrides o = {}) {
    const std::string length =
        o.body_length.empty() ? std::to_string(body.size())
                              : std::string(o.body_length);

    std::string head = "8=FIX.4.4";
    head += SOH;
    head += "9=" + length;
    head += SOH;
    head += body;

    std::uint32_t sum = 0;
    for (const char ch : head) {
        sum += static_cast<unsigned char>(ch);
    }
    sum %= 256U;

    std::string checksum;
    if (o.checksum.empty()) {
        checksum = std::to_string(sum);
        while (checksum.size() < 3) {
            checksum.insert(checksum.begin(), '0');
        }
    } else {
        checksum = std::string(o.checksum);
    }

    return head + "10=" + checksum + SOH;
}

[[nodiscard]] std::string logon_body(const std::string& extra = {}) {
    std::string body;
    body += "35=A";   body += SOH;
    body += "49=SENDER"; body += SOH;
    body += "56=TARGET"; body += SOH;
    body += "34=1";   body += SOH;
    body += "52=20260816-09:20:52"; body += SOH;
    body += "98=0";   body += SOH;
    body += "108=30"; body += SOH;
    body += extra;
    return body;
}

// Owns the raw message: ValidationError::value is a view into it, so the
// buffer must outlive every use of `result`. (Messages here are far longer
// than the small-string buffer, so moving the Outcome keeps the same bytes.)
struct Outcome {
    std::string raw;
    fix::ValidationResult<fix::Validator::max_errors> result;
    bool parsed{false};
};

[[nodiscard]] Outcome run(
    const std::string& raw,
    fix::ValidatorOptions options = {}) {

    Outcome out;
    out.raw = raw;

    const fix::Parser parser;
    const auto parsed = parser.parse(out.raw);

    out.parsed = parsed.ok();
    out.result = fix::Validator{options}.validate(out.raw, parsed.message);
    return out;
}

[[nodiscard]] const fix::ValidationError* find(
    const Outcome& o, fix::ValidationErrorCode code) {

    for (const auto& error : o.result) {
        if (error.code == code) {
            return &error;
        }
    }
    return nullptr;
}

[[nodiscard]] int count(const Outcome& o, fix::ValidationErrorCode code) {
    int n = 0;
    for (const auto& error : o.result) {
        n += error.code == code ? 1 : 0;
    }
    return n;
}

// ---------------------------------------------------------------------------

void test_correct_message_is_valid() {
    const auto out = run(build(logon_body()));
    CHECK(out.parsed);
    CHECK(out.result.ok());
}

void test_body_length_too_large() {
    const std::string body = logon_body();
    const auto out = run(build(body, {.body_length = "9999"}));

    const auto* e = find(out, fix::ValidationErrorCode::BodyLengthMismatch);
    CHECK(e != nullptr);
    if (e != nullptr) {
        CHECK(e->tag == 9);
        CHECK(e->value == "9999");
        // "8=FIX.4.4<SOH>" is 10 bytes, so tag 9 starts at offset 10.
        CHECK(e->position == 10);
    }
}

void test_body_length_off_by_one_is_caught() {
    const std::string body = logon_body();
    const std::string off = std::to_string(body.size() - 1);
    const auto out = run(build(body, {.body_length = off}));
    CHECK(find(out, fix::ValidationErrorCode::BodyLengthMismatch) != nullptr);

    const std::string off2 = std::to_string(body.size() + 1);
    const auto out2 = run(build(body, {.body_length = off2}));
    CHECK(find(out2, fix::ValidationErrorCode::BodyLengthMismatch) != nullptr);
}

void test_non_numeric_body_length() {
    const auto out = run(build(logon_body(), {.body_length = "abc"}));
    const auto* e = find(out, fix::ValidationErrorCode::InvalidBodyLength);
    CHECK(e != nullptr);
    if (e != nullptr) {
        CHECK(e->tag == 9);
        CHECK(e->value == "abc");
    }
    CHECK(find(out, fix::ValidationErrorCode::BodyLengthMismatch) == nullptr);
}

void test_body_length_check_can_be_disabled() {
    const auto out = run(
        build(logon_body(), {.body_length = "9999"}),
        {.check_body_length = false});

    CHECK(find(out, fix::ValidationErrorCode::BodyLengthMismatch) == nullptr);
}

void test_duplicate_tag_is_reported_once() {
    std::string extra;
    extra += "55=MSFT"; extra += SOH;
    extra += "55=AAPL"; extra += SOH;
    extra += "55=GOOG"; extra += SOH;

    const auto out = run(build(logon_body(extra)));

    CHECK(count(out, fix::ValidationErrorCode::DuplicateTag) == 1);

    const auto* e = find(out, fix::ValidationErrorCode::DuplicateTag);
    CHECK(e != nullptr);
    if (e != nullptr) {
        CHECK(e->tag == 55);
        CHECK(e->value == "AAPL");  // second occurrence
    }
}

void test_two_different_duplicates_are_both_reported() {
    std::string extra;
    extra += "55=MSFT"; extra += SOH;
    extra += "54=1";    extra += SOH;
    extra += "55=AAPL"; extra += SOH;
    extra += "54=2";    extra += SOH;

    const auto out = run(build(logon_body(extra)));
    CHECK(count(out, fix::ValidationErrorCode::DuplicateTag) == 2);
}

void test_duplicate_check_can_be_disabled() {
    std::string extra;
    extra += "55=MSFT"; extra += SOH;
    extra += "55=AAPL"; extra += SOH;

    const auto out = run(
        build(logon_body(extra)),
        {.check_duplicate_tags = false});

    CHECK(find(out, fix::ValidationErrorCode::DuplicateTag) == nullptr);
}

void test_no_duplicates_in_clean_message() {
    const auto out = run(build(logon_body()));
    CHECK(find(out, fix::ValidationErrorCode::DuplicateTag) == nullptr);
}

void test_checksum_error_reports_position_and_value() {
    const std::string raw = build(logon_body(), {.checksum = "000"});
    const auto out = run(raw);

    const auto* e = find(out, fix::ValidationErrorCode::ChecksumMismatch);
    CHECK(e != nullptr);
    if (e != nullptr) {
        CHECK(e->tag == 10);
        CHECK(e->value == "000");
        CHECK(e->position == raw.rfind("10="));
    }
}

void test_body_length_not_confused_by_tag_10_in_a_value() {
    // "10=" inside a value, not at a field boundary, must not be taken as the
    // checksum field when measuring the body.
    std::string extra;
    extra += "58=note 10=5 inside"; extra += SOH;

    const auto out = run(build(logon_body(extra)));
    CHECK(out.result.ok());
}

} // namespace

int main() {
    test_correct_message_is_valid();
    test_body_length_too_large();
    test_body_length_off_by_one_is_caught();
    test_non_numeric_body_length();
    test_body_length_check_can_be_disabled();
    test_duplicate_tag_is_reported_once();
    test_two_different_duplicates_are_both_reported();
    test_duplicate_check_can_be_disabled();
    test_no_duplicates_in_clean_message();
    test_checksum_error_reports_position_and_value();
    test_body_length_not_confused_by_tag_10_in_a_value();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All body length / duplicate tag tests passed\n";
    return EXIT_SUCCESS;
}
