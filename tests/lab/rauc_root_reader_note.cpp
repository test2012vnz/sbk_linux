#include "rauc_journal_readers.hpp"
#include <sbk_edge/platform/linux/config_branch_reader_note.hpp>

namespace {
namespace readers = sbk::edge::root_journal_readers;
using sbk::edge::platform::linux::make_sbk_edge_note;
[[gnu::used,gnu::section(".note.sbk.edge.root-readers"),gnu::aligned(4)]]
const auto root_reader_note=make_sbk_edge_note(readers::support_text,readers::note_type);
#if defined(SBK_EDGE_LAB_INSTALL_GENERATION_READERS)
[[gnu::used,gnu::section(".note.sbk.edge.install-readers"),gnu::aligned(4)]]
const auto install_reader_note=make_sbk_edge_note(readers::install_support_text,readers::install_note_type);
#endif
#if defined(SBK_EDGE_LAB_DISPATCH_CAPACITY_TEST_NOTE) || defined(SBK_EDGE_LAB_FIXED_HEALTH)
[[gnu::used,gnu::section(".note.sbk.edge.dispatch-capacity"),gnu::aligned(4)]]
const auto dispatch_capacity_note=make_sbk_edge_note(readers::dispatch_capacity_text,readers::dispatch_capacity_note_type);
#endif
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
[[gnu::used,gnu::section(".note.sbk.edge.fixed-health"),gnu::aligned(4)]]
const auto fixed_health_note=make_sbk_edge_note(readers::fixed_health_text,readers::fixed_health_note_type);
[[gnu::used,gnu::section(".note.sbk.edge.lineage-checkpoint"),gnu::aligned(4)]]
#if defined(SBK_EDGE_LAB_LINEAGE_V3_READER)
const auto lineage_checkpoint_note=make_sbk_edge_note(readers::lineage_checkpoint_v3_text,readers::lineage_checkpoint_note_type);
#else
const auto lineage_checkpoint_note=make_sbk_edge_note(readers::lineage_checkpoint_text,readers::lineage_checkpoint_note_type);
#endif
#endif
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
[[gnu::used,gnu::section(".note.sbk.edge.health-window"),gnu::aligned(4)]]
const auto health_window_note=make_sbk_edge_note(readers::health_window_text,readers::health_window_note_type);
#endif
#if defined(SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2) && defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS) && defined(SBK_EDGE_LAB_LINEAGE_V3_READER)
namespace native=sbk::edge::platform::linux;
[[gnu::used,gnu::section(".note.sbk.edge.branch-abandonment"),gnu::aligned(4)]]
const auto branch_abandonment_note=make_sbk_edge_note(native::branch_abandonment_reader_format,native::branch_abandonment_reader_note_type);
#endif
}
