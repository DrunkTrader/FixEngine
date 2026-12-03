#include "fix_engine.hpp"

namespace fix {

EngineResult FixEngine::feed(
    std::span<const std::byte> bytes) noexcept {

    const auto ingestion = ingestor_.feed(bytes);

    if (!ingestion.ready()) {
        return {
            .ingestion = ingestion
        };
    }

    return decode(ingestion);
}

EngineResult FixEngine::process() noexcept {

    const auto ingestion = ingestor_.extract();

    if (!ingestion.ready()) {
        return {
            .ingestion = ingestion
        };
    }

    return decode(ingestion);
}

EngineResult FixEngine::decode(
    const IngestionResult& ingestion) noexcept {

    EngineResult result{
        .ingestion = ingestion
    };

    // The framed message occupies the buffer whether or not it parses, so
    // record its size first. Otherwise consume() would do nothing after a
    // parse failure and process() would keep returning the same message.
    current_message_size_ = ingestion.consumed;

    result.parsed = parser_.parse(ingestion.message);

    if (!result.parsed.ok()) {
        return result;
    }

    result.validation =
        validator_.validate(
            ingestion.message,
            result.parsed.message
        );

    return result;
}

} // namespace fix