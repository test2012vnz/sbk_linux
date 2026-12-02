#include <sbk_edge/config/startup_metadata.hpp>
#include <gtest/gtest.h>
#include <string>

namespace sbk::edge::config {
TEST(StartupMetadataTest, HashesExactlyTheBytesThatTheCallerParsed) {
    const auto value = describe_startup("{}", "sbk.manager.run-config", 2); ASSERT_TRUE(value);
    EXPECT_EQ(value->schema_version, 2U); EXPECT_EQ(value->schema_id, "sbk.manager.run-config");
    EXPECT_EQ(value->sha256, "44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a");
    ASSERT_TRUE(describe_startup("{}\n", value->schema_id, 2)); EXPECT_NE(describe_startup("{}\n", value->schema_id, 2)->sha256, value->sha256);
}
TEST(StartupMetadataTest, BoundsVersionsAndIdentifiersBeforeAllocatingAReceipt) {
    EXPECT_FALSE(describe_startup("", "sbk.runtime.run-config", 1));
    EXPECT_FALSE(describe_startup(std::string(startup_document_max_bytes + 1, 'x'), "sbk.runtime.run-config", 1));
    for (const auto id : {"", ".wrong", "Upper", "bad/path"}) { EXPECT_FALSE(describe_startup("{}", id, 1)); }
    EXPECT_FALSE(describe_startup("{}", std::string(65, 'x'), 1));
    EXPECT_FALSE(describe_startup("{}", "valid", 0)); EXPECT_FALSE(describe_startup("{}", "valid", 65536));
}
TEST(StartupMetadataTest, HashingAloneDoesNotPretendToValidateOrAuthenticateConfiguration) {
    EXPECT_TRUE(describe_startup("not-json", "valid", 1));
}
}
