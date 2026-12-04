#include "rauc_journal_readers.hpp"
#include <cstddef>
#include <cstdint>

namespace {
namespace readers = sbk::edge::root_journal_readers;
template<std::size_t Bytes>
struct alignas(4) Note {
    std::uint32_t name_size, body_size, type;
    char name[8]; char body[(Bytes+3U)&~std::size_t{3}];
};
template<std::size_t Size>
constexpr auto note(const char (&text)[Size], std::uint32_t type) {
    constexpr auto bytes=Size-1;
    using Record=Note<bytes>;
    static_assert(offsetof(Record,body)==20 && sizeof(Record)==20+((bytes+3U)&~std::size_t{3}));
    Record value{8,static_cast<std::uint32_t>(bytes),type,{'S','B','K','E','D','G','E','\0'},{}};
    for (std::size_t i=0;i<bytes;++i) { value.body[i]=text[i]; }
    return value;
}
[[gnu::used,gnu::section(".note.sbk.edge.root-readers"),gnu::aligned(4)]]
const auto root_reader_note=note(readers::support_text,readers::note_type);
#if defined(SBK_EDGE_LAB_INSTALL_GENERATION_READERS)
[[gnu::used,gnu::section(".note.sbk.edge.install-readers"),gnu::aligned(4)]]
const auto install_reader_note=note(readers::install_support_text,readers::install_note_type);
#endif
#if defined(SBK_EDGE_LAB_DISPATCH_CAPACITY_TEST_NOTE)
// Unit fixture only. Native actors advertise after the full backend is wired.
[[gnu::used,gnu::section(".note.sbk.edge.dispatch-capacity"),gnu::aligned(4)]]
const auto dispatch_capacity_note=note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
#endif
}
