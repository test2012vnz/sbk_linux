#pragma once

#include "rauc_atomic_file.hpp"
#include "rauc_install_journal.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <fcntl.h>
#include <sys/stat.h>

namespace sbk::edge::rauc_fallback_journal {
namespace journal = rauc_install_journal;
namespace observation = rauc_fallback_record;
namespace atomic = rauc_atomic_file;
namespace files = root_reader_source;
using boot_effect_lab::Fd;
using boot_effect_lab::need;

// Component publisher only: native admission and every reader floor must be
// established by its owner before calling this. Publishing grants no effect.
class Journal {
public:
    using Cut = atomic::Cut;
    Journal(int directory, int lease, unsigned uid = 0, unsigned gid = 0, Cut cut = {},rauc_record_publication::Publisher* publication=nullptr)
        : directory_(::fcntl(directory, F_DUPFD_CLOEXEC, 3)), lease_(::fcntl(lease, F_DUPFD_CLOEXEC, 3)),
          uid_(uid), gid_(gid), cut_(std::move(cut)),publication_(publication) { check_lease(); }

    journal::Begin publish(const observation::Record& value) const {
        const auto owner = history();
        const auto state = owner.snapshot();
        const auto name = observation::name(value.generation, value.boot);
        const auto bytes = observation::encode(value);
        if (exists(name)) {
            need(read(name) == bytes, "fallback observation is immutable");
            if(publication_){(void)publication_->publish(name,bytes,[](std::string_view){return false;},{});}
            else{atomic::synchronize(directory_.get(), name, bytes, uid_, gid_);}
            check_lease();
            return journal::Begin::already_recorded;
        }
        need(!state.staging && state.latest_good &&
            state.latest_good->bytes == fallback_previous(value), "fallback observation requires current committed predecessor");
        need(!state.fallback_attempts || value.before.source_attempts < *state.fallback_attempts,
             "a new fallback boot must consume another source attempt");
        const auto reference = journal::fallback_reference(value, [this](const std::string& leaf) { return read(leaf); });
        need(observation::bound(value, reference.evidence()) && state.entries < journal::native_health_ready_entries,
             "fallback observation binding or health reservation");
        if(publication_){
            publication_->check_completion_capacity();
            (void)publication_->publish(name,bytes,[](std::string_view){return false;},[this](rauc_record_publication::Step step){
                if(!cut_){return;}
                using S=rauc_record_publication::Step;
                switch(step){
                case S::created:cut_(atomic::Step::opened);break;
                case S::written:cut_(atomic::Step::written);break;
                case S::file_synced:cut_(atomic::Step::file_synced);break;
                case S::renamed:cut_(atomic::Step::linked);break;
                case S::directory_synced:cut_(atomic::Step::directory_synced);break;
                }
            });
        }else{atomic::publish(directory_.get(), name, bytes, uid_, gid_, [this](atomic::Step step) {
            if (cut_) { cut_(step); }
            if (step == atomic::Step::file_synced || step == atomic::Step::linked || step == atomic::Step::directory_synced) { check_lease(); }
        });}
        check_lease();
        return journal::Begin::published;
    }

    std::optional<observation::Record> lookup(std::uint32_t generation, std::string_view boot) const {
        const auto state = history().snapshot(); (void)state;
        const auto name = observation::name(generation, boot);
        if (!exists(name)) { return {}; }
        const auto decoded = observation::decode(read(name));
        need(decoded && decoded->generation == generation && decoded->boot == boot, "fallback observation filename binding");
        return decoded;
    }

private:
    journal::Journal history() const {
        return {directory_.get(), lease_.get(), journal::DisarmPolicy::required, uid_, gid_, {}, journal::FallbackPolicy::supported,publication_};
    }
    void check_lease() const { const auto owner = history(); (void)owner; }
    std::string fallback_previous(const observation::Record& value) const {
        return read(journal::Leaf{value.generation, journal::Kind::last_good, value.previous_revision}.name());
    }
    std::string read(const std::string& name) const {
        if(auto mapped=rauc_record_publication::logical_read(publication_,directory_.get(),name)){return *mapped;}
        const auto file = files::open_file(directory_.get(), name.c_str());
        const auto before = files::stat(file.get());
        need(S_ISREG(before.st_mode) && before.st_uid == uid_ && before.st_gid == gid_ && before.st_nlink == 1 &&
             (before.st_mode & 07777) == 0600 && before.st_size > 0 && before.st_size <= 4096, "fallback observation protected file");
        std::string bytes(static_cast<std::size_t>(before.st_size), '\0'); struct stat named{};
        need(files::read_at(file.get(), 0, {reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()}) &&
             files::same(before, files::stat(file.get())) && !::fstatat(directory_.get(), name.c_str(), &named, AT_SYMLINK_NOFOLLOW) &&
             files::same(before, named), "fallback observation file changed");
        return bytes;
    }
    bool exists(const std::string& name) const {
        if(rauc_record_publication::logical_read(publication_,directory_.get(),name)){return true;}
        struct stat named{};if(!::fstatat(directory_.get(),name.c_str(),&named,AT_SYMLINK_NOFOLLOW)){return true;}
        need(errno==ENOENT,"fallback observation lookup");return false;
    }
    Fd directory_, lease_;
    unsigned uid_, gid_;
    Cut cut_;
    rauc_record_publication::Publisher* publication_{};
};
} // namespace sbk::edge::rauc_fallback_journal
