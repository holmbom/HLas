#include "file_io.h"
#include "test_data.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

using namespace HLas::detail;

#define CHECK(expr) do { if (!(expr)) { printf("  FAIL: %s (line %d)\n", #expr, __LINE__); ++fails; } } while(0)

static const char* kTestFile = testdata::kLas;

int test_file_io() {
    int fails = 0;
    printf("test_file_io:\n");

    // Open nonexistent file — kräver ingen testdata
    {
        MappedFile f;
        ErrorCode err = f.open("nonexistent_file.xyz");
        CHECK(err == ErrorCode::FileNotFound);
        CHECK(!f.is_open());
        CHECK(f.data() == nullptr);
        CHECK(f.size() == 0);
    }

    // Lägena — på en egen fil, ingen testdata behövs.
    {
        const std::string path = testdata::tmp_path("hlas_file_io_modes." + std::to_string(
            (long long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");
        {
            std::FILE* out = testdata::fopen_utf8(path, "wb");
            CHECK(out != nullptr);
            if (out) {
                uint8_t bytes[256];
                for (int i = 0; i < 256; ++i) bytes[i] = uint8_t(i);
                CHECK(std::fwrite(bytes, 1, sizeof bytes, out) == sizeof bytes);
                std::fclose(out);
            }
        }

        // writable_data() finns bara i Write.
        {
            MappedFile r;
            CHECK(r.open(path.c_str(), MapMode::Read) == ErrorCode::Ok);
            CHECK(r.writable_data() == nullptr);
            MappedFile s;
            CHECK(s.open(path.c_str(), MapMode::SharedRead) == ErrorCode::Ok);
            CHECK(s.writable_data() == nullptr);
        }

        // En SharedRead som öppnats FÖRE skrivaren ser den skrivna byten utan
        // att öppnas om. Det är hela skälet till läget: en omklassning syns i
        // varje öppen läsare direkt.
        {
            MappedFile reader;
            CHECK(reader.open(path.c_str(), MapMode::SharedRead) == ErrorCode::Ok);
            const uint8_t before = reader.is_open() ? reader.data()[100] : 0;
            CHECK(before == 100);
            {
                MappedFile writer;
                CHECK(writer.open(path.c_str(), MapMode::Write) == ErrorCode::Ok);
                CHECK(writer.writable_data() != nullptr);
                CHECK(writer.size() == reader.size());
                if (writer.writable_data()) writer.writable_data()[100] = 0xEE;

#ifdef _WIN32
                // En andra skrivare nekas: Write delar inte skrivning.
                MappedFile second;
                CHECK(second.open(path.c_str(), MapMode::Write) == ErrorCode::FileOpenFailed);
                CHECK(!second.is_open());

                // Och en vanlig Read nekas medan skrivaren har filen öppen,
                // eftersom Read inte delar skrivning. Det är därför cachens
                // läsare öppnar i SharedRead och inte i Read.
                MappedFile plain;
                CHECK(plain.open(path.c_str(), MapMode::Read) == ErrorCode::FileOpenFailed);
                CHECK(!plain.is_open());
#endif
            }
            if (reader.is_open()) CHECK(reader.data()[100] == 0xEE);

            // En läsare som öppnas efteråt ser samma sak.
            MappedFile later;
            CHECK(later.open(path.c_str(), MapMode::SharedRead) == ErrorCode::Ok);
            if (later.is_open()) CHECK(later.data()[100] == 0xEE);
        }

        // Flyttkonstruktorn och flyttilldelningen bär läget med sig, och
        // stängningen nollar det.
        {
            MappedFile a;
            CHECK(a.open(path.c_str(), MapMode::Write) == ErrorCode::Ok);
            uint8_t* const w = a.writable_data();
            CHECK(w != nullptr);
            MappedFile b(std::move(a));
            CHECK(a.writable_data() == nullptr);
            CHECK(b.writable_data() == w);

            MappedFile c;
            c = std::move(b);
            CHECK(b.writable_data() == nullptr);
            CHECK(c.writable_data() == w);

            c.close();
            CHECK(c.writable_data() == nullptr);
        }

        // same_file: samma fil genom två öppningar, men inte en annan fil med
        // samma innehåll och storlek — det är fallet en ombyggd cache ger.
        {
            const std::string twin = path + ".twin";
            {
                std::FILE* out = testdata::fopen_utf8(twin, "wb");
                CHECK(out != nullptr);
                if (out) {
                    uint8_t bytes[256];
                    for (int i = 0; i < 256; ++i) bytes[i] = uint8_t(i);
                    bytes[100] = 0xEE;    // som path efter skrivningen ovan
                    CHECK(std::fwrite(bytes, 1, sizeof bytes, out) == sizeof bytes);
                    std::fclose(out);
                }
            }
            MappedFile a, b, t;
            CHECK(a.open(path.c_str(), MapMode::SharedRead) == ErrorCode::Ok);
            CHECK(b.open(path.c_str(), MapMode::Write) == ErrorCode::Ok);
            CHECK(t.open(twin.c_str(), MapMode::SharedRead) == ErrorCode::Ok);
            CHECK(a.same_file(b));
            CHECK(b.same_file(a));
            CHECK(t.size() == a.size());
            CHECK(!a.same_file(t));
            MappedFile closed;
            CHECK(!a.same_file(closed));
            t.close();
            testdata::remove_utf8(twin);
        }

        testdata::remove_utf8(path);
    }

    if (!testdata::exists(kTestFile)) {
        printf("  SKIP (resten) — %s saknas\n", kTestFile);
        return fails;
    }

    // Open existing LAS file
    {
        MappedFile f;
        CHECK(!f.is_open());
        ErrorCode err = f.open(kTestFile);
        CHECK(err == ErrorCode::Ok);
        CHECK(f.is_open());
        CHECK(f.size() > 0);
        CHECK(f.data() != nullptr);
        CHECK(std::memcmp(f.data(), "LASF", 4) == 0);
    }

    // Move constructor
    {
        MappedFile a;
        a.open(kTestFile);
        const uint8_t* ptr = a.data();
        size_t sz = a.size();

        MappedFile b(std::move(a));
        CHECK(!a.is_open());
        CHECK(a.data() == nullptr);
        CHECK(b.is_open());
        CHECK(b.data() == ptr);
        CHECK(b.size() == sz);
    }

    // Move assignment
    {
        MappedFile a;
        a.open(kTestFile);
        const uint8_t* ptr = a.data();
        size_t sz = a.size();

        MappedFile b;
        b = std::move(a);
        CHECK(!a.is_open());
        CHECK(b.is_open());
        CHECK(b.data() == ptr);
        CHECK(b.size() == sz);
    }

    // Double close is safe
    {
        MappedFile f;
        f.open(kTestFile);
        f.close();
        f.close(); // should not crash
        CHECK(!f.is_open());
    }

    if (fails == 0)
        printf("  All passed.\n");

    return fails;
}
