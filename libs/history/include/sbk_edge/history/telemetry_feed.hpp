#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <array>
#include <filesystem>
#include <optional>
#include <sys/types.h>

namespace sbk::edge::history {

inline constexpr std::size_t max_feed_points = 128;
inline constexpr auto feed_file = "history.sock";

struct FeedPoint {
    domain::PointKey key;
    domain::PointQuality quality{};
    std::int64_t monotonic_ms{};
    std::optional<double> value;
};

struct FeedBatch {
    domain::DeviceSnapshotStamp stamp;
    std::array<FeedPoint, max_feed_points> points;
    std::size_t count{};
};

class FeedPublisher {
public:
    explicit FeedPublisher(const std::filesystem::path& socket);
    ~FeedPublisher();
    FeedPublisher(const FeedPublisher&) = delete;
    FeedPublisher& operator=(const FeedPublisher&) = delete;
    [[nodiscard]] bool offer(const domain::DeviceSnapshot&) const noexcept;

private:
    int fd_{-1};
    std::string path_;
};

class FeedReceiver {
public:
    FeedReceiver(const std::filesystem::path& socket, uid_t runtime_uid);
    ~FeedReceiver();
    FeedReceiver(const FeedReceiver&) = delete;
    FeedReceiver& operator=(const FeedReceiver&) = delete;
    enum class Result { sample, empty, rejected };
    [[nodiscard]] Result take(FeedBatch&) const noexcept;

private:
    int fd_{-1};
    int lock_{-1};
    std::filesystem::path path_;
    uid_t uid_{};
};

}  // namespace sbk::edge::history
