#include "formatter.hpp"

#include <array>
#include <iomanip>
#include <sstream>

namespace fix {

namespace {

struct TagInfo {
    Tag tag;
    std::string_view name;
    std::string_view type;
};

// Deliberately limited to fields whose names and types are certain for
// FIX 4.2/4.4. An unlisted tag prints as "Unknown" rather than risk a
// wrong name.
inline constexpr std::array<TagInfo, 46> tag_table{{
    {1,   "Account",          "String"},
    {6,   "AvgPx",            "Price"},
    {8,   "BeginString",      "String"},
    {9,   "BodyLength",       "int"},
    {10,  "CheckSum",         "String"},
    {11,  "ClOrdID",          "String"},
    {14,  "CumQty",           "Qty"},
    {15,  "Currency",         "String"},
    {17,  "ExecID",           "String"},
    {21,  "HandlInst",        "char"},
    {31,  "LastPx",           "Price"},
    {32,  "LastQty",          "Qty"},
    {34,  "MsgSeqNum",        "int"},
    {35,  "MsgType",          "String"},
    {37,  "OrderID",          "String"},
    {38,  "OrderQty",         "Qty"},
    {39,  "OrdStatus",        "char"},
    {40,  "OrdType",          "char"},
    {41,  "OrigClOrdID",      "String"},
    {43,  "PossDupFlag",      "Boolean"},
    {44,  "Price",            "Price"},
    {45,  "RefSeqNum",        "int"},
    {49,  "SenderCompID",     "String"},
    {50,  "SenderSubID",      "String"},
    {52,  "SendingTime",      "UTCTimestamp"},
    {54,  "Side",             "char"},
    {55,  "Symbol",           "String"},
    {56,  "TargetCompID",     "String"},
    {57,  "TargetSubID",      "String"},
    {58,  "Text",             "String"},
    {59,  "TimeInForce",      "char"},
    {60,  "TransactTime",     "UTCTimestamp"},
    {97,  "PossResend",       "Boolean"},
    {98,  "EncryptMethod",    "int"},
    {99,  "StopPx",           "Price"},
    {108, "HeartBtInt",       "int"},
    {112, "TestReqID",        "String"},
    {115, "OnBehalfOfCompID", "String"},
    {122, "OrigSendingTime",  "UTCTimestamp"},
    {123, "GapFillFlag",      "Boolean"},
    {128, "DeliverToCompID",  "String"},
    {141, "ResetSeqNumFlag",  "Boolean"},
    {150, "ExecType",         "char"},
    {151, "LeavesQty",        "Qty"},
    {89,  "Signature",        "data"},
    {93,  "SignatureLength",  "int"},
}};

[[nodiscard]] const TagInfo* find_tag(Tag tag) noexcept {
    for (const auto& info : tag_table) {
        if (info.tag == tag) {
            return &info;
        }
    }
    return nullptr;
}

[[nodiscard]] std::string field_line(const FixField& field) {
    std::string line = "  Tag ";
    line += std::to_string(field.tag);
    line += " (";
    line += Formatter::tagName(field.tag);
    line += "): ";
    line += field.value;
    line += '\n';
    return line;
}

} // namespace

std::string_view Formatter::tagName(Tag tag) noexcept {
    const auto* info = find_tag(tag);
    return info != nullptr ? info->name : "Unknown";
}

std::string_view Formatter::tagType(Tag tag) noexcept {
    const auto* info = find_tag(tag);
    return info != nullptr ? info->type : "Unknown";
}

std::string_view Formatter::messageTypeName(
    std::string_view msg_type) noexcept {

    struct Entry {
        std::string_view code;
        std::string_view name;
    };

    static constexpr std::array<Entry, 12> names{{
        {"0", "Heartbeat"},
        {"1", "TestRequest"},
        {"2", "ResendRequest"},
        {"3", "Reject"},
        {"4", "SequenceReset"},
        {"5", "Logout"},
        {"8", "ExecutionReport"},
        {"9", "OrderCancelReject"},
        {"A", "Logon"},
        {"D", "NewOrderSingle"},
        {"F", "OrderCancelRequest"},
        {"G", "OrderCancelReplaceRequest"},
    }};

    for (const auto& entry : names) {
        if (entry.code == msg_type) {
            return entry.name;
        }
    }

    return "Unknown";
}

std::string_view Formatter::errorText(ValidationErrorCode code) noexcept {

    switch (code) {
        case ValidationErrorCode::None:
            return "No error";
        case ValidationErrorCode::MissingBeginString:
            return "Missing BeginString (8)";
        case ValidationErrorCode::MissingBodyLength:
            return "Missing BodyLength (9)";
        case ValidationErrorCode::MissingMsgType:
            return "Missing MsgType (35)";
        case ValidationErrorCode::MissingSenderCompId:
            return "Missing SenderCompID (49)";
        case ValidationErrorCode::MissingTargetCompId:
            return "Missing TargetCompID (56)";
        case ValidationErrorCode::MissingMsgSeqNum:
            return "Missing MsgSeqNum (34)";
        case ValidationErrorCode::MissingSendingTime:
            return "Missing SendingTime (52)";
        case ValidationErrorCode::MissingBodyTag:
            return "Missing a tag required for this message type";
        case ValidationErrorCode::UnknownMessageType:
            return "No validation rules for this MsgType";
        case ValidationErrorCode::MissingChecksum:
            return "Missing CheckSum (10)";
        case ValidationErrorCode::InvalidChecksum:
            return "CheckSum is not a number from 0 to 255";
        case ValidationErrorCode::ChecksumMismatch:
            return "CheckSum does not match the message bytes";
        case ValidationErrorCode::InvalidBodyLength:
            return "BodyLength is not a valid number";
        case ValidationErrorCode::BodyLengthMismatch:
            return "BodyLength does not match the message body";
        case ValidationErrorCode::DuplicateTag:
            return "Tag appears more than once";
    }

    return "Unknown error";
}

bool Formatter::isHeaderTag(Tag tag) noexcept {
    switch (tag) {
        case 8:   // BeginString
        case 9:   // BodyLength
        case 35:  // MsgType
        case 34:  // MsgSeqNum
        case 43:  // PossDupFlag
        case 49:  // SenderCompID
        case 50:  // SenderSubID
        case 52:  // SendingTime
        case 56:  // TargetCompID
        case 57:  // TargetSubID
        case 97:  // PossResend
        case 115: // OnBehalfOfCompID
        case 122: // OrigSendingTime
        case 128: // DeliverToCompID
            return true;
        default:
            return false;
    }
}

bool Formatter::isTrailerTag(Tag tag) noexcept {
    return tag == 93 || tag == 89 || tag == 10;
}

FormattedMessage Formatter::format(const FixMessage<>& message) const {

    FormattedMessage out;

    for (const FixField& field : message) {
        if (isHeaderTag(field.tag)) {
            out.header += field_line(field);
        } else if (isTrailerTag(field.tag)) {
            out.trailer += field_line(field);
        } else {
            out.body += field_line(field);
        }
    }

    out.summary = "FIX Message Summary:\n";
    out.summary += "  Total fields: " + std::to_string(message.size()) + "\n";

    if (const auto* begin = message.find(8)) {
        out.summary += "  BeginString: ";
        out.summary += begin->value;
        out.summary += '\n';
    }

    if (const auto* type = message.find(35)) {
        out.summary += "  MsgType: ";
        out.summary += type->value;
        out.summary += " (";
        out.summary += messageTypeName(type->value);
        out.summary += ")\n";
    }

    return out;
}

std::string Formatter::formatValidationResult(
    const Result& result,
    std::string_view raw_message) const {

    std::string out;

    if (result.ok()) {
        out += "Validation PASSED\n";
    } else {
        out += "Validation FAILED\n";
        out += "  Errors (" + std::to_string(result.size()) + "):\n";

        std::size_t index = 1;

        for (const ValidationError& error : result) {
            out += "    [" + std::to_string(index++) + "] ";

            if (error.tag != 0) {
                out += "Tag " + std::to_string(error.tag) + ": ";
            }

            out += errorText(error.code);

            if (!error.value.empty()) {
                out += " (value '";
                out += error.value;
                out += "')";
            }

            if (error.position != 0) {
                out += " at byte " + std::to_string(error.position);
            }

            out += '\n';
        }
    }

    if (!raw_message.empty()) {
        out += "\nRaw message length: " +
               std::to_string(raw_message.size()) + " bytes\n";
    }

    return out;
}

std::string Formatter::formatDetailed(const FixMessage<>& message) const {

    std::ostringstream out;

    out << "=== Detailed FIX Message ===\n\n";

    out << std::left << std::setw(6) << "Tag"
        << std::setw(20) << "Name"
        << std::setw(14) << "Type"
        << "Value\n";

    out << std::string(70, '-') << '\n';

    for (const FixField& field : message) {
        out << std::left << std::setw(6) << field.tag
            << std::setw(20) << tagName(field.tag)
            << std::setw(14) << tagType(field.tag)
            << field.value << '\n';
    }

    return out.str();
}

std::string Formatter::toReadableString(const FixMessage<>& message) const {

    std::string out;
    bool first = true;

    for (const FixField& field : message) {
        if (!first) {
            out += '|';
        }

        first = false;

        out += std::to_string(field.tag);
        out += '=';
        out += field.value;
    }

    return out;
}

} // namespace fix
