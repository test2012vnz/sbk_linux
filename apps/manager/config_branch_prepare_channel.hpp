#pragma once

#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include <sbk_edge/update/root_job_broker.hpp>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>

namespace sbk::edge::manager::linux::branch_prepare_channel {
// Private inherited socket, same host and ABI. The request contains only
// node identities. Both ends derive the operation from the existing lease.
using Frame=std::array<std::uint64_t,10>;
enum class Kind : std::uint64_t { new_target=1, existing_target=2, durable=3 };
inline constexpr std::uint64_t protocol_version=1;

inline Frame frame(Kind kind,const storage::BranchAbandonmentTarget& pin) noexcept {
    return {protocol_version,static_cast<std::uint64_t>(kind),pin.container.device,pin.container.inode,
        pin.container_lock.device,pin.container_lock.inode,pin.root.device,pin.root.inode,pin.owner_lock.device,pin.owner_lock.inode};
}
inline storage::BranchAbandonmentTarget target(const Frame& message) noexcept {
    return {{message[2],message[3]},{message[4],message[5]},{message[6],message[7]},{message[8],message[9]}};
}
inline bool live(const storage::FileOperation& work) noexcept {
    const auto timed=[&]{return !work.stop.stop_requested()&&std::chrono::steady_clock::now()<work.deadline;};
    return timed()&&(!work.admitted||work.admitted(work.admission_context))&&timed();
}
inline bool send(int fd,const Frame& value,const storage::FileOperation& work) noexcept {
    return live(work)&&::send(fd,value.data(),sizeof(value),MSG_DONTWAIT|MSG_NOSIGNAL)==sizeof(value);
}
inline std::optional<Frame> receive(int fd,update::RootJobBrokerPeer peer,const storage::FileOperation& work) noexcept {
    while(live(work)){
        pollfd item{fd,POLLIN,0};
        const auto ready=::poll(&item,1,5);
        if(!ready||(ready<0&&errno==EINTR)){continue;}
        if(ready!=1||!(item.revents&POLLIN)){break;}
        Frame frame{};
        alignas(cmsghdr) std::array<char,CMSG_SPACE(sizeof(ucred))> control{};
        iovec buffer{frame.data(),sizeof(frame)};
        msghdr message{};
        message.msg_iov=&buffer;
        message.msg_iovlen=1;
        message.msg_control=control.data();
        message.msg_controllen=control.size();
        const auto size=::recvmsg(fd,&message,MSG_DONTWAIT|MSG_CMSG_CLOEXEC);
        if(size<0&&(errno==EINTR||errno==EAGAIN)){continue;}
        if(size!=sizeof(frame)||(message.msg_flags&(MSG_TRUNC|MSG_CTRUNC))||!live(work)){break;}
        auto* header=CMSG_FIRSTHDR(&message);
        if(!header||header->cmsg_level!=SOL_SOCKET||header->cmsg_type!=SCM_CREDENTIALS||
            header->cmsg_len!=CMSG_LEN(sizeof(ucred))||CMSG_NXTHDR(&message,header)){break;}
        ucred actual{};
        std::memcpy(&actual,CMSG_DATA(header),sizeof(actual));
        if(actual.pid==peer.pid&&actual.uid==peer.uid&&actual.gid==peer.gid&&frame[0]==protocol_version){return frame;}
        break;
    }
    return {};
}
}  // namespace sbk::edge::manager::linux::branch_prepare_channel
