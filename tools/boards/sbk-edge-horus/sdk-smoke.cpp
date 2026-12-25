// SDK/runtime ABI smoke only. Board boot, IO and persistence require bench tests.
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <sqlite3.h>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <iostream>
#include <span>
#include <thread>

int main(int argc, char** argv) {
    static_assert(std::endian::native == std::endian::little);
    static_assert(OPENSSL_VERSION_MAJOR >= 3);
    if (argc != 3 || std::strcmp(OpenSSL_version(OPENSSL_VERSION), argv[1]) != 0 ||
        std::strcmp(sqlite3_libversion(), argv[2]) != 0) {
        std::cerr << "SDK/runtime version mismatch\n";
        return 1;
    }
    const std::array<unsigned char, 3> input{'a', 'b', 'c'};
    const std::span<const unsigned char> view{input};
    const std::array<unsigned char, 32> expected{
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_Digest(view.data(), view.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != expected.size() || std::memcmp(digest.data(), expected.data(), expected.size()) != 0) {
        return 2;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open(":memory:", &database) != SQLITE_OK) {
        sqlite3_close(database);
        return 3;
    }
    const int result = sqlite3_exec(database,
        "BEGIN; CREATE TABLE smoke(value INTEGER); INSERT INTO smoke VALUES(42); COMMIT;",
        nullptr, nullptr, nullptr);
    const int closed = sqlite3_close(database);
    if (result != SQLITE_OK || closed != SQLITE_OK) {
        return 4;
    }
    std::atomic<bool> executed{false};
    const auto start = std::chrono::steady_clock::now();
    {
        std::jthread worker([&executed] { executed.store(true); });
    }
    if (!executed.load() || std::chrono::steady_clock::now() < start) {
        return 5;
    }
    std::cout << OpenSSL_version(OPENSSL_VERSION) << "\nSQLite " << sqlite3_libversion()
              << "\nC++20/thread/crypto/SQL smoke passed\n";
    return 0;
}
