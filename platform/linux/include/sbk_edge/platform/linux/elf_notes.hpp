#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace sbk::edge::platform::linux {
inline constexpr std::size_t elf64_max_program_headers = 128, elf64_max_note_bytes = 65536;

template<std::size_t BodyBytes>
struct alignas(4) SbkEdgeNote {
    std::uint32_t name_size, body_size, type;
    char name[8];
    char body[(BodyBytes + 3U) & ~std::size_t{3}];
};

template<std::size_t Size>
constexpr auto make_sbk_edge_note(const char (&text)[Size], std::uint32_t type) {
    constexpr auto bytes = Size - 1;
    using Record = SbkEdgeNote<bytes>;
    static_assert(offsetof(Record, body) == 20 && sizeof(Record) == 20 + ((bytes + 3U) & ~std::size_t{3}));
    Record value{8, static_cast<std::uint32_t>(bytes), type, {'S', 'B', 'K', 'E', 'D', 'G', 'E', '\0'}, {}};
    for (std::size_t i = 0; i < bytes; ++i) { value.body[i] = text[i]; }
    return value;
}

namespace elf_notes_detail {
struct InvalidElf {};

inline void need(bool valid) {
    if (!valid) { throw InvalidElf{}; }
}

inline std::uint32_t little32(std::span<const unsigned char> bytes, std::size_t at) {
    need(at <= bytes.size() && bytes.size() - at >= 4);
    std::uint32_t value{};
    for (unsigned i = 0; i < 4; ++i) { value |= static_cast<std::uint32_t>(bytes[at + i]) << (8U * i); }
    return value;
}

inline std::uint64_t little64(std::span<const unsigned char> bytes, std::size_t at) {
    return little32(bytes, at) | (static_cast<std::uint64_t>(little32(bytes, at + 4)) << 32U);
}
} // namespace elf_notes_detail

// Visits bounded PT_NOTE bytes in x86-64/AArch64 ELF. Section headers are
// irrelevant. Strings include the exact byte count (including any trailing
// NUL). The visitor decides which duplicates and values its contract accepts.
// ReadAt consumes a span synchronously. I/O exceptions propagate to its caller.
template<class ReadAt, class Visitor>
bool visit_elf64_notes(std::uint64_t file_bytes, ReadAt&& read_at, Visitor&& visit) {
    using namespace elf_notes_detail;
    try {
        const auto read = [&](std::uint64_t at, std::size_t size) {
            need(at <= file_bytes && size <= file_bytes - at);
            std::vector<unsigned char> bytes(size);
            if (size) { need(read_at(at, std::span<unsigned char>(bytes))); }
            return bytes;
        };
        const auto bytes = read(0, 64);
        need(bytes[0] == 0x7f && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F' &&
            bytes[4] == 2 && bytes[5] == 1 && bytes[6] == 1);
        const auto kind = static_cast<unsigned>(bytes[16]) | (static_cast<unsigned>(bytes[17]) << 8U);
        const auto machine = static_cast<unsigned>(bytes[18]) | (static_cast<unsigned>(bytes[19]) << 8U);
        need((kind == 2 || kind == 3) && (machine == 62 || machine == 183) && little32(bytes, 20) == 1 &&
            bytes[52] == 64 && bytes[53] == 0 && bytes[54] == 56 && bytes[55] == 0);
        const std::size_t count = static_cast<std::size_t>(bytes[56]) | (static_cast<std::size_t>(bytes[57]) << 8U);
        const auto offset = little64(bytes, 32);
        need(count >= 1 && count <= elf64_max_program_headers && offset >= 64 && offset % 8 == 0);
        const auto headers = read(offset, count * 56);
        std::size_t total{};
        for (std::size_t index = 0; index < count; ++index) {
            const auto header = index * 56;
            if (little32(headers, header) != 4) { continue; }
            const auto start = little64(headers, header + 8);
            const auto length = little64(headers, header + 32);
            need(length <= elf64_max_note_bytes - total && start % 4 == 0);
            total += static_cast<std::size_t>(length);
            const auto segment = read(start, static_cast<std::size_t>(length));
            std::size_t at{};
            while (at < segment.size()) {
                need(segment.size() - at >= 12);
                const auto name_size = little32(segment, at);
                const auto body_size = little32(segment, at + 4);
                const auto type = little32(segment, at + 8);
                const auto padded_name = (static_cast<std::uint64_t>(name_size) + 3U) & ~std::uint64_t{3};
                const auto padded_body = (static_cast<std::uint64_t>(body_size) + 3U) & ~std::uint64_t{3};
                need(padded_name + padded_body <= segment.size() - at - 12U);
                const auto name = at + 12U;
                const auto body = name + static_cast<std::size_t>(padded_name);
                const auto* data = reinterpret_cast<const char*>(segment.data());
                need(visit(type, std::string_view(data + name, name_size), std::string_view(data + body, body_size)));
                at = body + static_cast<std::size_t>(padded_body);
            }
        }
        return true;
    } catch (const InvalidElf&) {
        return false;
    }
}
} // namespace sbk::edge::platform::linux
