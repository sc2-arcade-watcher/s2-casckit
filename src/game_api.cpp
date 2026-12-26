// SPDX-License-Identifier: BSD-3-Clause
#include "game_api.h"

#include <optional>

namespace casckit {
namespace {

// Field numbers of Request and Response.
constexpr std::uint32_t kCreateGame = 1;
constexpr std::uint32_t kJoinGame = 2;
constexpr std::uint32_t kQuit = 8;
constexpr std::uint32_t kErrors = 98;

constexpr std::uint32_t kRandomRace = 4;

void addVarint(std::string& out, std::uint64_t value) {
    for (; value > 0x7F; value >>= 7)
        out += static_cast<char>(value | 0x80);
    out += static_cast<char>(value);
}

std::string number(std::uint32_t field, std::uint64_t value) {
    std::string out;
    addVarint(out, field << 3);
    addVarint(out, value);
    return out;
}

/// A text or a message inside another one.
std::string block(std::uint32_t field, std::string_view content) {
    std::string out;
    addVarint(out, field << 3 | 2);
    addVarint(out, content.size());
    return out.append(content);
}

struct Field {
    std::uint32_t field = 0;
    std::uint64_t number = 0; ///< Of a varint.
    std::string_view content; ///< Of a block.
};

std::optional<std::uint64_t> takeVarint(std::string_view& in) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64 && !in.empty(); shift += 7) {
        const auto byte = static_cast<std::uint8_t>(in.front());
        in.remove_prefix(1);
        value |= std::uint64_t{byte & 0x7Fu} << shift;
        if (byte < 0x80)
            return value;
    }
    return std::nullopt;
}

std::optional<Field> takeField(std::string_view& in) {
    const auto tag = takeVarint(in);
    if (!tag)
        return std::nullopt;
    Field field;
    field.field = static_cast<std::uint32_t>(*tag >> 3);
    std::uint64_t size = 0;
    switch (*tag & 7) {
    case 0: {
        const auto value = takeVarint(in);
        if (!value)
            return std::nullopt;
        field.number = *value;
        return field;
    }
    case 1:
        size = 8;
        break;
    case 2: {
        const auto value = takeVarint(in);
        if (!value)
            return std::nullopt;
        size = *value;
        break;
    }
    case 5:
        size = 4;
        break;
    default:
        return std::nullopt;
    }
    if (size > in.size())
        return std::nullopt;
    field.content = in.substr(0, static_cast<std::size_t>(size));
    in.remove_prefix(static_cast<std::size_t>(size));
    return field;
}

/// @param command    Whose answer it must be.
/// @param errorField Where that answer has its error. The text for it is in the next field.
std::string problemOf(std::string_view answer, std::uint32_t command, std::uint32_t errorField) {
    constexpr const char* kUnreadable = "the client's answer cannot be read";
    bool answered = false;
    std::uint64_t error = 0;
    std::string details;
    std::string general;
    while (!answer.empty()) {
        const auto field = takeField(answer);
        if (!field)
            return kUnreadable;
        if (field->field == kErrors)
            general.append(general.empty() ? "" : "; ").append(field->content);
        if (field->field != command)
            continue;
        answered = true;
        for (std::string_view inner = field->content; !inner.empty();) {
            const auto part = takeField(inner);
            if (!part)
                return kUnreadable;
            if (part->field == errorField)
                error = part->number;
            else if (part->field == errorField + 1)
                details = part->content;
        }
    }
    if (!answered) // Otherwise the general errors are only warnings.
        return general.empty() ? kUnreadable : general;
    if (error == 0)
        return {};
    return details.empty() ? "error " + std::to_string(error) : details;
}

} // namespace

std::string createGameRequest(const Match& match) {
    constexpr std::uint32_t kParticipant = 1;
    constexpr std::uint32_t kComputer = 2;
    return block(kCreateGame, block(1, block(1, match.map)) + block(3, number(1, kParticipant)) +
                                  block(3, number(1, kComputer) + number(2, kRandomRace) +
                                               number(3, match.level)) +
                                  number(6, 1)); // In real time.
}

std::string joinGameRequest(const Match& match) {
    // The client insists on an interface: raw data and the score. Nothing asks for them later.
    return block(kJoinGame, number(1, match.race) + block(3, number(1, 1) + number(2, 1)));
}

std::string quitRequest() {
    return block(kQuit, "");
}

std::string createGameProblem(std::string_view answer) {
    return problemOf(answer, kCreateGame, 1);
}

std::string joinGameProblem(std::string_view answer) {
    return problemOf(answer, kJoinGame, 2);
}

} // namespace casckit
