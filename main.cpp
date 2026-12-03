// floofix_demo
//
//   floofix_demo              parse and validate a few sample messages
//   floofix_demo serve [port] run a FIX TCP server and print what arrives
//
// The sample messages are built with a correctly measured BodyLength and
// CheckSum, then deliberately broken in different ways.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

#include "formatter.hpp"
#include "parser.hpp"
#include "tcp_server.hpp"
#include "validator.hpp"

namespace {

constexpr char SOH = '\x01';

// `body` is every field from tag 35 onward, each terminated by SOH.
[[nodiscard]] std::string frame(const std::string& body) {

    std::string head = "8=FIX.4.2";
    head += SOH;
    head += "9=" + std::to_string(body.size());
    head += SOH;
    head += body;

    std::uint32_t sum = 0;

    for (const char ch : head) {
        sum += static_cast<unsigned char>(ch);
    }

    std::string checksum = std::to_string(sum % 256U);

    while (checksum.size() < 3) {
        checksum.insert(checksum.begin(), '0');
    }

    return head + "10=" + checksum + SOH;
}

[[nodiscard]] std::string new_order(std::string_view symbol) {

    std::string body;

    const auto add = [&body](std::string_view field) {
        body += field;
        body += SOH;
    };

    add("35=D");
    add("49=SENDER");
    add("56=TARGET");
    add("34=2");
    add("52=20260528-09:20:52");
    add("11=ORDERID");
    add("55=" + std::string(symbol));
    add("54=1");
    add("38=1000");
    add("40=2");
    add("44=150.5");

    return frame(body);
}

void show(const char* title, const std::string& raw) {

    const fix::Formatter formatter;

    std::cout << "\n=== " << title << " ===\n";

    const auto parsed = fix::Parser{}.parse(raw);

    if (!parsed.ok()) {
        std::cout << "Parse failed at byte " << parsed.error.position << '\n';
        return;
    }

    const auto text = formatter.format(parsed.message);

    std::cout << text.summary
              << "Header:\n" << text.header
              << "Body:\n"   << text.body
              << "Trailer:\n" << text.trailer;

    const auto validation = fix::Validator{}.validate(raw, parsed.message);

    std::cout << '\n' << formatter.formatValidationResult(validation, raw);
}

int run_samples() {

    const std::string good = new_order("MSFT");

    show("Valid NewOrderSingle", good);

    // Change one byte of a value. BodyLength is unchanged but the CheckSum
    // no longer matches.
    std::string corrupted = good;
    corrupted.replace(corrupted.find("MSFT"), 4, "MSFX");
    show("Corrupted in transit (checksum mismatch)", corrupted);

    // Claim a wrong BodyLength, keeping the header otherwise intact.
    std::string wrong_length = good;
    wrong_length.replace(wrong_length.find("9="), 4, "9=999");
    show("Wrong BodyLength", wrong_length);

    return 0;
}

int serve(std::uint16_t port) {

    fix::TcpConfig config;
    config.port = port;

    fix::TcpServer server(config);

    std::mutex print_mutex;
    const fix::Formatter formatter;

    fix::MessageCallback callbacks;

    callbacks.on_message = [&](const fix::EngineResult& result) {
        std::lock_guard<std::mutex> lock(print_mutex);

        std::cout << "\n--- message ---\n";

        if (!result.parsed_ok()) {
            std::cout << "Could not parse (byte "
                      << result.parsed.error.position << ")\n";
            return;
        }

        std::cout << formatter.formatDetailed(result.parsed.message)
                  << formatter.formatValidationResult(
                         result.validation, result.ingestion.message);
    };

    callbacks.on_error = [&](const std::string& error) {
        std::lock_guard<std::mutex> lock(print_mutex);
        std::cerr << "error: " << error << '\n';
    };

    server.setCallbacks(callbacks);

    if (!server.start()) {
        std::cerr << "Could not start the server on port " << port << '\n';
        return 1;
    }

    std::cout << "Listening on port " << server.port()
              << ". Press Enter to stop.\n";

    std::string line;
    std::getline(std::cin, line);

    server.stop();

    const auto& stats = server.getStats();

    std::cout << "\nmessages received:   " << stats.messages_received
              << "\nparsed:              " << stats.messages_parsed
              << "\nvalid:               " << stats.messages_validated
              << "\nvalidation failures: " << stats.validation_failures
              << "\nparse failures:      " << stats.parse_failures
              << "\nbytes received:      " << stats.bytes_received << '\n';

    return 0;
}

} // namespace

int main(int argc, char** argv) {

    if (argc >= 2 && std::string_view(argv[1]) == "serve") {

        const long port = argc >= 3 ? std::strtol(argv[2], nullptr, 10) : 9876;

        if (port < 0 || port > 65535) {
            std::cerr << "Port must be between 0 and 65535\n";
            return 2;
        }

        return serve(static_cast<std::uint16_t>(port));
    }

    return run_samples();
}
