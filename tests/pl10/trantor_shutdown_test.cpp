#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThread.h>
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <thread>

namespace sbk::edge::manager::web::test {
TEST(WebLoopShutdown, ForeignQuitCompletesBeforeLoopThreadDestroysWakeupDescriptor) {
    using namespace std::chrono_literals;
    for (unsigned iteration = 0; iteration < 500; ++iteration) {
        std::atomic<bool> entered{false};
        trantor::EventLoopThread thread("PL10QuitLoop");
        thread.run();
        auto* loop = thread.getLoop();
        ASSERT_NE(loop, nullptr);
        loop->queueInLoop([&, loop] {
            entered.store(true, std::memory_order_release);
            // Exit immediately on observing quit, without waiting for its wakeup write.
            while (loop->isRunning()) { std::this_thread::yield(); }
        });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        ASSERT_TRUE(entered.load(std::memory_order_acquire));
        loop->quit();
        thread.wait();
    }
}
}  // namespace sbk::edge::manager::web::test
