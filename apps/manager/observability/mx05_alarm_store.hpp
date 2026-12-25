#pragma once

#include <sbk_edge/observability/alarm_lifecycle.hpp>

#include <filesystem>
#include <memory>

struct sqlite3;

namespace sbk::edge::manager {

// One connection, transferred from startup to the single alarm worker.
class Mx05AlarmStore final {
public:
    enum class Save { committed, unchanged, unknown };

    explicit Mx05AlarmStore(const std::filesystem::path&);
    [[nodiscard]] observability::AlarmCheckpoint read() const;
    [[nodiscard]] Save save(const observability::AlarmCheckpoint& before,
        const observability::AlarmCheckpoint& after);

private:
    struct Owner {
        Owner() = default;
        ~Owner();
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
        int fd{-1};
    };
    struct Close { void operator()(sqlite3*) const noexcept; };
    Owner owner_;
    std::unique_ptr<sqlite3, Close> connection_;
};

}  // namespace sbk::edge::manager
