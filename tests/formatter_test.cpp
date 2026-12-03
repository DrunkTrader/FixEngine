#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "formatter.hpp"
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

[[nodiscard]] bool contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

[[nodiscard]] std::string logon() {
    std::string raw;
    raw += "8=FIX.4.4";            raw += SOH;
    raw += "9=65";                 raw += SOH;
    raw += "35=A";                 raw += SOH;
    raw += "49=SENDER";            raw += SOH;
    raw += "56=TARGET";            raw += SOH;
    raw += "34=1";                 raw += SOH;
    raw += "52=20260816-09:20:52"; raw += SOH;
    raw += "98=0";                 raw += SOH;
    raw += "108=30";               raw += SOH;
    raw += "10=000";               raw += SOH;
    return raw;
}

void test_tag_names() {
    using fix::Formatter;

    CHECK(Formatter::tagName(35) == "MsgType");
    CHECK(Formatter::tagName(55) == "Symbol");
    CHECK(Formatter::tagName(10) == "CheckSum");

    // Regression: the old table labelled tag 14 "ExecTransType".
    CHECK(Formatter::tagName(14) == "CumQty");

    CHECK(Formatter::tagName(9999) == "Unknown");
    CHECK(Formatter::tagType(9999) == "Unknown");
    CHECK(Formatter::tagType(44) == "Price");
}

void test_message_type_names() {
    using fix::Formatter;

    CHECK(Formatter::messageTypeName("A") == "Logon");
    CHECK(Formatter::messageTypeName("D") == "NewOrderSingle");

    // Regression: the old code parsed "8" as a tag number and reported
    // "BeginString" instead of ExecutionReport.
    CHECK(Formatter::messageTypeName("8") == "ExecutionReport");

    CHECK(Formatter::messageTypeName("ZZ") == "Unknown");
}

void test_format_splits_header_body_trailer() {
    const std::string raw = logon();
    const auto parsed = fix::Parser{}.parse(raw);
    CHECK(parsed.ok());

    const auto out = fix::Formatter{}.format(parsed.message);

    CHECK(contains(out.header, "Tag 35 (MsgType): A"));
    CHECK(contains(out.header, "Tag 49 (SenderCompID): SENDER"));
    CHECK(contains(out.body, "Tag 108 (HeartBtInt): 30"));
    CHECK(contains(out.trailer, "Tag 10 (CheckSum): 000"));

    CHECK(!contains(out.body, "Tag 35"));
    CHECK(!contains(out.header, "Tag 108"));

    CHECK(contains(out.summary, "Total fields: 10"));
    CHECK(contains(out.summary, "BeginString: FIX.4.4"));
    CHECK(contains(out.summary, "MsgType: A (Logon)"));
}

void test_format_keeps_wire_order() {
    const std::string raw = logon();
    const auto parsed = fix::Parser{}.parse(raw);
    const auto out = fix::Formatter{}.format(parsed.message);

    // 49 (SenderCompID) was sent before 56 (TargetCompID), then 34.
    const auto p49 = out.header.find("Tag 49");
    const auto p56 = out.header.find("Tag 56");
    const auto p34 = out.header.find("Tag 34");

    CHECK(p49 != std::string::npos);
    CHECK(p49 < p56);
    CHECK(p56 < p34);
}

void test_readable_string_uses_separator() {
    std::string raw = "8=FIX.4.4";
    raw += SOH;
    raw += "35=A";
    raw += SOH;
    raw += "34=7";
    raw += SOH;

    const auto parsed = fix::Parser{}.parse(raw);

    // Regression: the old code never emitted the separator.
    CHECK(fix::Formatter{}.toReadableString(parsed.message)
          == "8=FIX.4.4|35=A|34=7");

    CHECK(fix::Formatter{}.toReadableString(fix::FixMessage<>{}).empty());
}

void test_detailed_table_lists_names_and_types() {
    const std::string raw = logon();
    const auto parsed = fix::Parser{}.parse(raw);

    const std::string table = fix::Formatter{}.formatDetailed(parsed.message);

    CHECK(contains(table, "Detailed FIX Message"));
    CHECK(contains(table, "MsgType"));
    CHECK(contains(table, "SendingTime"));
    CHECK(contains(table, "UTCTimestamp"));
    CHECK(contains(table, "20260816-09:20:52"));
}

void test_validation_result_passed() {
    const fix::Formatter::Result ok{};
    CHECK(contains(fix::Formatter{}.formatValidationResult(ok), "PASSED"));
}

void test_validation_result_failed_shows_details() {
    fix::Formatter::Result result{};
    result.add(fix::ValidationErrorCode::BodyLengthMismatch, 9, 10, "9999");
    result.add(fix::ValidationErrorCode::MissingChecksum, 10);

    const std::string text =
        fix::Formatter{}.formatValidationResult(result, "0123456789");

    CHECK(contains(text, "FAILED"));
    CHECK(contains(text, "Errors (2)"));
    CHECK(contains(text, "Tag 9: BodyLength does not match"));
    CHECK(contains(text, "(value '9999')"));
    CHECK(contains(text, "at byte 10"));
    CHECK(contains(text, "Tag 10: Missing CheckSum"));
    CHECK(contains(text, "Raw message length: 10 bytes"));
}

void test_every_error_code_has_text() {
    using fix::ValidationErrorCode;

    constexpr ValidationErrorCode codes[] = {
        ValidationErrorCode::MissingBeginString,
        ValidationErrorCode::MissingBodyLength,
        ValidationErrorCode::MissingMsgType,
        ValidationErrorCode::MissingSenderCompId,
        ValidationErrorCode::MissingTargetCompId,
        ValidationErrorCode::MissingMsgSeqNum,
        ValidationErrorCode::MissingSendingTime,
        ValidationErrorCode::MissingBodyTag,
        ValidationErrorCode::UnknownMessageType,
        ValidationErrorCode::MissingChecksum,
        ValidationErrorCode::InvalidChecksum,
        ValidationErrorCode::ChecksumMismatch,
        ValidationErrorCode::InvalidBodyLength,
        ValidationErrorCode::BodyLengthMismatch,
        ValidationErrorCode::DuplicateTag,
    };

    for (const auto code : codes) {
        const auto text = fix::Formatter::errorText(code);
        CHECK(!text.empty());
        CHECK(text != "Unknown error");
    }
}

} // namespace

int main() {
    test_tag_names();
    test_message_type_names();
    test_format_splits_header_body_trailer();
    test_format_keeps_wire_order();
    test_readable_string_uses_separator();
    test_detailed_table_lists_names_and_types();
    test_validation_result_passed();
    test_validation_result_failed_shows_details();
    test_every_error_code_has_text();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All formatter tests passed\n";
    return EXIT_SUCCESS;
}
