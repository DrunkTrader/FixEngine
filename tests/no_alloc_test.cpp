// Proves the "no dynamic allocation" claim for the parsing path.
//
// The global operator new is replaced with a counting version. Messages are
// built *outside* the counted region (building a std::string allocates);
// everything the library does with them happens *inside* it and must
// allocate nothing.
//
// Not covered, by design: the Formatter (builds std::strings for display)
// and the TcpServer (threads, per-connection receive buffers). The claim is
// about framing, tokenizing, parsing and validating.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "fix_engine.hpp"
#include "ingestion.hpp"
#include "parser.hpp"
#include "tokenizer.hpp"
#include "validator.hpp"

namespace {

std::atomic<std::size_t> g_allocations{0};
std::atomic<bool> g_counting{false};

[[nodiscard]] void* counted_alloc(std::size_t size) {
    if (g_counting.load(std::memory_order_relaxed)) {
        g_allocations.fetch_add(1, std::memory_order_relaxed);
    }

    if (void* p = std::malloc(size != 0 ? size : 1)) {
        return p;
    }

    throw std::bad_alloc();
}

} // namespace

void* operator new(std::size_t size) { return counted_alloc(size); }
void* operator new[](std::size_t size) { return counted_alloc(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

int failures = 0;

void check(bool ok, const char* what, const char* file, int line,
           std::size_t allocations = 0) {
    if (ok) {
        return;
    }

    std::cerr << "FAIL: " << file << ':' << line << " -> " << what;

    if (allocations != 0) {
        std::cerr << " (" << allocations << " allocation(s))";
    }

    std::cerr << '\n';
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

// Counts allocations between construction and finish().
class Scope {
public:
    Scope() {
        g_allocations.store(0);
        g_counting.store(true);
    }

    [[nodiscard]] std::size_t finish() {
        g_counting.store(false);
        return g_allocations.load();
    }
};

#define CHECK_NO_ALLOC(name, count) \
    check((count) == 0, name " allocated", __FILE__, __LINE__, (count))

constexpr char SOH = '\x01';

[[nodiscard]] std::span<const std::byte> as_bytes(const std::string& s) {
    return std::as_bytes(std::span<const char>(s.data(), s.size()));
}

[[nodiscard]] std::string frame(const std::string& body,
                                std::string_view body_length_override = {},
                                int checksum_delta = 0) {
    std::string head = "8=FIX.4.4";
    head += SOH;
    head += "9=";
    head += body_length_override.empty() ? std::to_string(body.size())
                                         : std::string(body_length_override);
    head += SOH;
    head += body;

    std::uint32_t sum = 0;
    for (const char ch : head) {
        sum += static_cast<unsigned char>(ch);
    }
    sum = (sum + static_cast<std::uint32_t>(checksum_delta)) % 256U;

    std::string checksum = std::to_string(sum);
    while (checksum.size() < 3) {
        checksum.insert(checksum.begin(), '0');
    }

    return head + "10=" + checksum + SOH;
}

[[nodiscard]] std::string new_order(const std::string& extra = {}) {
    std::string body;
    const auto add = [&body](const char* field) {
        body += field;
        body += SOH;
    };

    add("35=D");
    add("49=SENDER");
    add("56=TARGET");
    add("34=2");
    add("52=20260528-09:20:52");
    add("11=ORDERID");
    add("55=MSFT");
    add("54=1");
    add("38=1000");
    add("40=2");
    add("44=150.5");
    body += extra;
    return body;
}

// ---------------------------------------------------------------------------

static_assert(noexcept(fix::Tokenizer::tokenize(std::string_view{})),
              "tokenize must not throw");
static_assert(noexcept(fix::Validator{}.validate(std::string_view{},
                                                 fix::FixMessage<>{})),
              "validate must not throw");
static_assert(noexcept(std::declval<fix::FixEngine&>().feed(
                  std::span<const std::byte>{})),
              "engine feed must not throw");
static_assert(noexcept(std::declval<fix::FixEngine&>().process()),
              "engine process must not throw");

void test_counter_detects_allocations() {
    // Guards against the whole file passing vacuously.
    Scope scope;
    int* volatile p = new int(7);
    delete p;
    const std::size_t n = scope.finish();
    CHECK(n >= 1);
}

void test_tokenizer_does_not_allocate() {
    const std::string raw = frame(new_order());

    Scope scope;
    const auto result = fix::Tokenizer::tokenize(raw);
    const std::size_t n = scope.finish();

    CHECK(result.ok());
    CHECK_NO_ALLOC("tokenize", n);
}

void test_validator_does_not_allocate_on_valid_message() {
    const std::string raw = frame(new_order());
    const auto parsed = fix::Parser{}.parse(raw);
    const fix::Validator validator;

    Scope scope;
    const auto result = validator.validate(raw, parsed.message);
    const std::size_t n = scope.finish();

    CHECK(result.ok());
    CHECK_NO_ALLOC("validate (valid)", n);
}

void test_validator_does_not_allocate_when_reporting_errors() {
    // Wrong BodyLength, wrong checksum, and a duplicated tag: the error
    // path must be allocation-free too.
    const std::string raw =
        frame(new_order(std::string("55=AAPL") + SOH), "9999", 1);
    const auto parsed = fix::Parser{}.parse(raw);
    const fix::Validator validator;

    Scope scope;
    const auto result = validator.validate(raw, parsed.message);
    const std::size_t n = scope.finish();

    CHECK(!result.ok());
    CHECK(result.size() >= 3);
    CHECK_NO_ALLOC("validate (errors)", n);
}

void test_engine_single_message() {
    const std::string raw = frame(new_order());
    fix::FixEngine engine;

    Scope scope;
    const auto result = engine.feed(as_bytes(raw));
    engine.consume();
    const std::size_t n = scope.finish();

    CHECK(result.valid());
    CHECK_NO_ALLOC("engine feed+consume", n);
}

void test_engine_split_reads() {
    const std::string raw = frame(new_order());
    fix::FixEngine engine;
    bool ready = false;

    Scope scope;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const auto result = engine.feed(
            as_bytes(raw).subspan(i, 1));
        ready = ready || result.ready();
    }
    engine.consume();
    const std::size_t n = scope.finish();

    CHECK(ready);
    CHECK_NO_ALLOC("engine byte-at-a-time feed", n);
}

void test_engine_batched_messages_and_unparseable_message() {
    // Three messages in one read, one of them framed but unparseable.
    std::string bad_body;
    bad_body += "35=A"; bad_body += SOH;
    bad_body += "=oops"; bad_body += SOH;

    const std::string stream =
        frame(new_order()) + frame(bad_body) + frame(new_order());

    fix::FixEngine engine;
    int seen = 0;
    int valid = 0;

    Scope scope;
    auto result = engine.feed(as_bytes(stream));

    for (int guard = 0; guard < 16 && result.ready(); ++guard) {
        ++seen;
        valid += result.valid() ? 1 : 0;
        engine.consume();
        result = engine.process();
    }

    const std::size_t n = scope.finish();

    CHECK(seen == 3);
    CHECK(valid == 2);
    CHECK_NO_ALLOC("engine batched drain", n);
}

void test_message_capacity_overflow_does_not_allocate() {
    fix::FixMessage<4> message;

    Scope scope;
    bool all_fit = true;
    for (fix::Tag tag = 1; tag <= 4; ++tag) {
        all_fit = message.push(tag, "v") && all_fit;
    }
    const bool overflow_rejected = !message.push(5, "v");
    const std::size_t n = scope.finish();

    CHECK(all_fit);
    CHECK(overflow_rejected);
    CHECK(message.size() == 4);
    CHECK_NO_ALLOC("FixMessage fill and overflow", n);
}

} // namespace

int main() {
    test_counter_detects_allocations();
    test_tokenizer_does_not_allocate();
    test_validator_does_not_allocate_on_valid_message();
    test_validator_does_not_allocate_when_reporting_errors();
    test_engine_single_message();
    test_engine_split_reads();
    test_engine_batched_messages_and_unparseable_message();
    test_message_capacity_overflow_does_not_allocate();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All allocation tests passed\n";
    return EXIT_SUCCESS;
}
