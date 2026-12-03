#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

#include "fix_engine.hpp"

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

[[nodiscard]] std::span<const std::byte> as_bytes(const std::string& s) {
    return std::as_bytes(std::span<const char>(s.data(), s.size()));
}

// Wraps `body` (fields from tag 35 on, each SOH-terminated) in a header with
// a correct BodyLength and a correct CheckSum.
[[nodiscard]] std::string frame(const std::string& body) {
    std::string head = "8=FIX.4.4";
    head += SOH;
    head += "9=" + std::to_string(body.size());
    head += SOH;
    head += body;

    std::uint32_t sum = 0;
    for (const char ch : head) {
        sum += static_cast<unsigned char>(ch);
    }
    sum %= 256U;

    std::string checksum = std::to_string(sum);
    while (checksum.size() < 3) {
        checksum.insert(checksum.begin(), '0');
    }

    return head + "10=" + checksum + SOH;
}

[[nodiscard]] std::string good_logon() {
    std::string body;
    body += "35=A";   body += SOH;
    body += "49=SENDER"; body += SOH;
    body += "56=TARGET"; body += SOH;
    body += "34=1";   body += SOH;
    body += "52=20260816-09:20:52"; body += SOH;
    body += "98=0";   body += SOH;
    body += "108=30"; body += SOH;
    return frame(body);
}

// Correctly framed (BodyLength and "10=" line up) but the tokenizer rejects
// it: the second field has an empty tag.
[[nodiscard]] std::string unparseable() {
    std::string body;
    body += "35=A"; body += SOH;
    body += "=oops"; body += SOH;
    return frame(body);
}

void test_unparseable_message_can_be_consumed() {
    fix::FixEngine engine;

    const std::string bad = unparseable();
    const auto result = engine.feed(as_bytes(bad));

    CHECK(result.ready());
    CHECK(!result.parsed_ok());
    CHECK(engine.buffered_bytes() == bad.size());

    // Before the fix, consume() was a no-op here and the bytes stayed.
    engine.consume();
    CHECK(engine.buffered_bytes() == 0);
}

void test_good_message_after_bad_one_is_reachable() {
    fix::FixEngine engine;

    const std::string bad = unparseable();
    const std::string good = good_logon();
    const std::string both = bad + good;

    auto first = engine.feed(as_bytes(both));
    CHECK(first.ready());
    CHECK(!first.parsed_ok());
    CHECK(first.ingestion.consumed == bad.size());

    engine.consume();
    CHECK(engine.buffered_bytes() == good.size());

    const auto second = engine.process();
    CHECK(second.ready());
    CHECK(second.parsed_ok());
    CHECK(second.valid());
    CHECK(second.parsed.message.get(35) == "A");

    engine.consume();
    CHECK(engine.buffered_bytes() == 0);
}

void test_drain_loop_over_many_messages_terminates() {
    fix::FixEngine engine;

    std::string stream;
    constexpr int kMessages = 6;

    for (int i = 0; i < kMessages; ++i) {
        stream += (i % 2 == 0) ? unparseable() : good_logon();
    }

    int seen = 0;
    int parsed = 0;

    auto result = engine.feed(as_bytes(stream));

    // A guard keeps a regression from hanging the test run.
    for (int guard = 0; guard < 100; ++guard) {
        if (!result.ready()) {
            break;
        }

        ++seen;
        parsed += result.parsed_ok() ? 1 : 0;

        engine.consume();
        result = engine.process();
    }

    CHECK(seen == kMessages);
    CHECK(parsed == kMessages / 2);
    CHECK(engine.buffered_bytes() == 0);
}

} // namespace

int main() {
    test_unparseable_message_can_be_consumed();
    test_good_message_after_bad_one_is_reachable();
    test_drain_loop_over_many_messages_terminates();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All engine recovery tests passed\n";
    return EXIT_SUCCESS;
}
