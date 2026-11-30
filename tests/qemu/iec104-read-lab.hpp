#pragma once

#include "evn-control-lab.hpp"
#include <sbk_edge/iec104/evn_listener.hpp>
#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
#include <sbk_edge/iec104/evn_archive_worker.hpp>
#endif

namespace sbk::edge::lab {

using Iec104ReadLab = iec104::EvnListener;

inline iec104::UtcSource fixture_iec104_utc(std::optional<std::uint64_t> epoch) {
    if (!epoch) { return {}; }
    return [epoch = *epoch, start = Iec104ReadLab::Clock::now()]() -> std::optional<std::uint64_t> {
        const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Iec104ReadLab::Clock::now() - start).count());
        return elapsed <= UINT64_MAX - epoch ? std::optional{epoch + elapsed} : std::nullopt;
    };
}

#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
inline bool seed_iec104_archive(const std::filesystem::path& path, iec104::EvnArchiveStation station,
    iec104::ArchiveLimits limits, std::uint64_t epoch, std::uint64_t retention, std::int16_t offset) {
    using Error = iec104::ArchiveError;
    iec104::EvnArchiveStore store;
    iec104::ArchiveState state;
    if (store.open(path, station, limits) != Error::none || store.state(state) != Error::none) {
        throw std::runtime_error("cannot open IEC104 seed archive");
    }
    if (state.last_sequence) { return false; }
    std::array<iec104::EvnArchiveSample, 7> batch;
    for (std::size_t i = 0; i < batch.size(); ++i) {
        const auto utc = i == 0 ? epoch - retention - 1000 : epoch - 360'000 + i * 1000;
        batch[i] = {station, 1, utc, offset, 1};
        batch[i].values[0] = static_cast<float>(i + 1);
    }
    if (store.append(batch, 0) != Error::none || store.append(std::span(batch).last(1), 0) != Error::quota) {
        throw std::runtime_error("cannot seed IEC104 fixture quota");
    }
    return true;
}
#endif

}  // namespace sbk::edge::lab
