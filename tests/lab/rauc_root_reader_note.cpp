#include "rauc_journal_readers.hpp"
#include <cstddef>
#include <cstdint>

namespace {
namespace readers = sbk::edge::root_journal_readers;
constexpr std::size_t body_bytes = sizeof(readers::support_text)-1;
struct alignas(4) Note {
    std::uint32_t name_size, body_size, type;
    char name[8]; char body[(body_bytes+3U)&~std::size_t{3}];
};
constexpr Note note() {
    Note value{8,static_cast<std::uint32_t>(body_bytes),readers::note_type,{'S','B','K','E','D','G','E','\0'},{}};
    for (std::size_t i=0;i<body_bytes;++i) { value.body[i]=readers::support_text[i]; } return value;
}
static_assert(offsetof(Note,body)==20 && sizeof(Note)==20+((body_bytes+3U)&~std::size_t{3}));
[[gnu::used,gnu::section(".note.sbk.edge.root-readers"),gnu::aligned(4)]]
const Note root_reader_note=note();
}
