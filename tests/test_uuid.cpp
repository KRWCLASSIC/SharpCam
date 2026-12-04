#include <string>

#include "check.h"
#include "uuid.h"

TEST(uuid_accepts_canonical_forms_and_normalises) {
    std::string out;
    CHECK(sc::normalize_uuid("3F2504E0-4F89-11D3-9A0C-0305E82C3301", out));
    CHECK(out == "3f2504e0-4f89-11d3-9a0c-0305e82c3301");
    CHECK(sc::normalize_uuid("{3f2504e0-4f89-11d3-9a0c-0305e82c3301}", out));
    CHECK(out == "3f2504e0-4f89-11d3-9a0c-0305e82c3301");
}

TEST(uuid_rejects_everything_else) {
    std::string out;
    CHECK(!sc::normalize_uuid(nullptr, out));
    CHECK(!sc::normalize_uuid("", out));
    CHECK(!sc::normalize_uuid("3f2504e0-4f89-11d3-9a0c-0305e82c330", out));    // short
    CHECK(!sc::normalize_uuid("3f2504e0-4f89-11d3-9a0c-0305e82c33011", out));  // long
    CHECK(!sc::normalize_uuid("3f2504e04f8911d39a0c0305e82c3301", out));       // no dashes
    CHECK(!sc::normalize_uuid("3f2504e0-4f89-11d3-9a0c-0305e82c330g", out));   // not hex
    CHECK(!sc::normalize_uuid("..\\..\\windows\\system32\\evil-path-00000", out));
    CHECK(!sc::normalize_uuid("3f2504e0/4f89/11d3/9a0c/0305e82c3301", out));
    CHECK(!sc::normalize_uuid("{3f2504e0-4f89-11d3-9a0c-0305e82c3301", out));  // unbalanced brace
}

TEST(uuid_format_roundtrip) {
    uint8_t b[16];
    CHECK(sc::parse_uuid("00112233-4455-6677-8899-aabbccddeeff", b));
    CHECK_EQ(b[0], 0x00);
    CHECK_EQ(b[7], 0x77);
    CHECK_EQ(b[15], 0xff);
    CHECK(sc::format_uuid(b) == "00112233-4455-6677-8899-aabbccddeeff");
}
