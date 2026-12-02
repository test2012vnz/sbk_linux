#include "rauc_effect_peer.hpp"
#include <gtest/gtest.h>

namespace {
using namespace sbk::edge::rauc_effect_peer;
const std::string op(32, '1');
Json frame(const std::vector<std::string>& args) { return {{"version", 1}, {"operation", op}, {"arguments", args}}; }
TEST(RaucEffectPeer, ClosedCommandsAndArity) {
    for (const auto& args : {std::vector<std::string>{"get-current"}, {"get-primary"}, {"get-state", "A"}, {"set-primary", "A"}, {"set-state", "B", "bad"}}) { EXPECT_TRUE(request(frame(args).dump(), op)); }
    for (const auto& args : {std::vector<std::string>{"install", "/tmp/a"}, {"set-primary", "../A"}, {"get-current", "extra"}, {"set-state", "B", "GOOD"}, {"get-state", "lower"}}) { EXPECT_FALSE(request(frame(args).dump(), op)); }
}
TEST(RaucEffectPeer, PeerCannotSupplyDeadlineGrantOrDifferentOperation) {
    auto value = frame({"set-primary", "A"}); value["deadline"] = 9000; EXPECT_FALSE(request(value.dump(), op)); value = frame({"set-primary", "A"}); value["admitted"] = true; EXPECT_FALSE(request(value.dump(), op));
    value = frame({"set-primary", "A"}); value["operation"] = std::string(32, '2'); EXPECT_FALSE(request(value.dump(), op)); value["version"] = 2; EXPECT_FALSE(request(value.dump(), op));
}
TEST(RaucEffectPeer, RejectsDuplicateOversizedAndNoncanonicalRoute) {
    EXPECT_FALSE(request("{\"version\":1,\"version\":1}", op)); EXPECT_FALSE(request(std::string(513, ' '), op)); EXPECT_FALSE(operation(std::string(32, '0'))); EXPECT_FALSE(operation("../state"));
    EXPECT_THROW(directory("../state"), std::exception); EXPECT_EQ(directory(op), "/run/rauc-gate/" + op);
}
}  // namespace
