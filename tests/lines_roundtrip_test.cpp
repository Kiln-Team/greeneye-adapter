// SPDX-License-Identifier: MIT
// Proves plain_split() matches Kiln's real kiln::hidden::encode() (tests/lines_hidden_lines.h, synced from Kiln)
// byte-for-byte on every edge case, and tests channel_excluded(). Built and run on Linux with ASan + UBSan.
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "chat/lines.h"
#include "lines_hidden_lines.h"
#include "services/kiln_chat.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* why) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s\n", why);
    } else {
        std::printf("PASS %s\n", why);
    }
}

// Oracle using Kiln's real hidden_lines.h: splitting `raw` at its first space and running kiln::hidden::encode()
// yields a single line byte-for-byte equal to `raw` (regardless of message id).
bool kiln_roundtrips_plain(std::string_view raw, std::string_view* out_ch = nullptr, std::string_view* out_data = nullptr) {
    if (raw.empty()) return false;
    const size_t sp = raw.find(' ');
    const std::string_view ch = sp == std::string_view::npos ? raw : raw.substr(0, sp);
    const std::string_view data = sp == std::string_view::npos ? std::string_view() : raw.substr(sp + 1);
    if (out_ch) *out_ch = ch;
    if (out_data) *out_data = data;
    const std::vector<std::string> lines1 = kiln::hidden::encode(ch, data, 1u);
    const std::vector<std::string> lines2 = kiln::hidden::encode(ch, data, 0x12345678u);
    return lines1.size() == 1 && lines1[0] == raw && lines2.size() == 1 && lines2[0] == raw;
}

void check_case(std::string_view raw, bool expect_accept, const char* label) {
    kgreeneye::lines::Split split{};
    const char* why = nullptr;
    const bool got = kgreeneye::lines::plain_split(raw, KILN_CHAT_MAX_TEXT, &split, &why);
    const bool oracle = kiln_roundtrips_plain(raw);
    bool ok = (got == expect_accept) && (got == oracle);
    if (got) {
        const auto encoded = kiln::hidden::encode(split.channel, split.data, 7u);
        kiln::hidden::Line parsed{};
        ok = ok && encoded.size() == 1 && encoded[0] == raw && kiln::hidden::parse(encoded[0], &parsed) && !parsed.framed &&
             parsed.channel == split.channel && parsed.text == split.data;
    } else {
        ok = ok && why != nullptr && *why != '\0';
    }
    check(ok, label);
    if (!ok) {
        std::printf("  detail: got=%d expect=%d oracle=%d len=%zu why=%s\n", got, expect_accept, oracle, raw.size(),
                    why ? why : "(null)");
    }
}

uint32_t next_rng(uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

}  // namespace

int main() {
    static_assert(KILN_CHAT_MAX_TEXT == kiln::hidden::kPlainLine, "plain line limit matches Kiln");
    static_assert(KILN_CHAT_HIDDEN_MAX_CHANNEL == kiln::hidden::kMaxChannel, "channel limit matches Kiln");

    // 1. Lines without a space
    check_case("/qdh1", true, "no space: /qdh1 round-trips byte-for-byte");
    check_case("/mth1", true, "no space: /mth1 round-trips byte-for-byte");
    check_case("/loot", true, "no space: /loot round-trips byte-for-byte");
    check_case("A", true, "no space: single-byte channel");
    check_case(std::string(32, 'C'), true, "no space: 32-byte max channel accepted");
    check_case(std::string(33, 'C'), false, "no space: 33-byte channel rejected");
    check_case("", false, "empty line rejected");

    // 2. Empty rest after space (trailing space would be dropped by encode!)
    check_case("/qdh1 ", false, "empty rest after space: '/qdh1 ' rejected (encode drops trailing space)");
    check_case("A ", false, "empty rest after space: 'A ' rejected");
    check_case(" ", false, "single space rejected");
    check_case(" /qdh1", false, "leading space rejected");
    check_case("\t/qdh1", false, "leading tab in channel rejected");

    // 3. Several spaces (including leading spaces in payload and trailing space when payload is non-empty)
    check_case("/qdh1  ", true, "two spaces: channel + ' ' + ' ' round-trips byte-for-byte");
    check_case("RAD1  a   b ", true, "several spaces and trailing space with non-empty payload round-trip");
    check_case("/ummp1 1 A 100 1 2 3 4 5 ", true, "trailing space after non-empty fields round-trips");
    check_case("CH     ", true, "channel followed by multiple spaces round-trips");

    // 4. Longest plain length (1024) and overflow (1025)
    check_case(std::string("/loot ") + std::string(1024 - 6, 'x'), true, "exact max length 1024 accepted");
    check_case(std::string(32, 'K') + " " + std::string(1024 - 33, 'y'), true, "max channel (32) + max total (1024) accepted");
    check_case(std::string("/loot ") + std::string(1025 - 6, 'x'), false, "length 1025 rejected (encode would split)");
    check_case(std::string("CH ") + std::string(1200, 'z'), false, "length 1203 rejected");

    // 5. Bytes above 127: valid UTF-8 vs invalid UTF-8 vs non-ASCII channel
    check_case("/loot Caf\xC3\xA9", true, "bytes > 127: valid 2-byte UTF-8 in data accepted");
    check_case("/loot \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", true, "bytes > 127: valid Cyrillic UTF-8 accepted");
    check_case("/loot \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", true, "bytes > 127: valid 3-byte CJK UTF-8 accepted");
    check_case("/loot \xF0\x9F\x9A\x80\xE2\x98\x83", true, "bytes > 127: valid 4-byte emoji UTF-8 accepted");
    check_case(std::string("/loot ") + std::string(1014, 'a') + "\xF0\x9F\x9A\x80", true,
               "bytes > 127: exact 1024-byte valid UTF-8 accepted");
    check_case("\xC3\xA9 data", false, "bytes > 127: UTF-8 in channel rejected");
    check_case("/loot \x80", false, "bytes > 127: lone continuation byte 0x80 rejected");
    check_case("/loot \xE9", false, "bytes > 127: lone Latin-1 byte 0xE9 rejected");
    check_case("/loot \xFF", false, "bytes > 127: invalid byte 0xFF rejected");
    check_case("/loot \xC0\xAF", false, "bytes > 127: overlong 2-byte UTF-8 rejected");
    check_case("/loot \xE0\x80\xAF", false, "bytes > 127: overlong 3-byte UTF-8 rejected");
    check_case("/loot \xED\xA0\x80", false, "bytes > 127: UTF-16 surrogate U+D800 rejected");
    check_case("/loot \xF4\x90\x80\x80", false, "bytes > 127: above U+10FFFF rejected");
    check_case("/loot \xE2\x98", false, "bytes > 127: truncated 3-byte UTF-8 rejected");

    // 6. Control characters
    check_case(std::string_view("/loot a\0b", 9), false, "embedded NUL byte rejected");
    check_case("/loot a\tb", false, "tab control byte rejected");
    check_case("/loot a\nb", false, "newline control byte rejected");
    check_case("/loot a\rb", false, "carriage return control byte rejected");
    check_case("/loot a\x1f" "b", false, "0x1F control byte rejected");
    check_case("/loot a\x7f" "b", false, "DEL 0x7F rejected");
    check_case("A\x7f x", false, "DEL in channel rejected");

    // 7. Kiln frame prefix ("~<digits> ") vs near-misses
    check_case("CH ~1 7 1/2 YWJj", false, "frame-like payload '~1 ...' rejected");
    check_case("CH ~0 ", false, "frame-like payload '~0 ' rejected");
    check_case("CH ~999999 x", false, "frame-like payload '~999999 x' rejected");
    check_case("CH ~1", true, "near-miss '~1' without space accepted");
    check_case("CH ~ x", true, "near-miss '~ x' without digits accepted");
    check_case("CH ~abc x", true, "near-miss '~abc x' accepted");
    check_case("CH ~~1 x", true, "near-miss '~~1 x' accepted");
    check_case("CH ok ~1 x", true, "near-miss '~1 ' not at start of payload accepted");

    // 8. Real sample lines across all 23 channels of the 8 sending Greeneye mods
    const char* const kRealSamples[] = {
        "DSH1 Q",
        "RAD1 H",
        "RAD1 S 1 1.00 0.50 1 1 0 1 0.80 0.70",
        "/mth1", "/mth2", "/mth3", "/mth4", "/mth5",
        "/mt1 123.5 45.0 -678.25",
        "/mt2 123.5 45.0 -678.25",
        "/mt3 123.5 45.0 -678.25",
        "/mt4 123.5 45.0 -678.25",
        "/mt5 123.5 45.0 -678.25",
        "/mtp1 1",
        "/mta1 10 20 30",
        "/hhh1",
        "/hhq1",
        "/hht1 2",
        "/qdh1",
        "/qdk1 101:5,202:0,303:12",
        "/qdk1+ 404:1,505:99",
        "/loot",
        "/loot pause on",
        "/loot pause off",
        "/loot list",
        "/loot full",
        "/loot count 101 202 303",
        "/loot set +101 -202 =303:50",
        "/tph1", "/tph2", "/tph3",
        "/tpg1 1 10.5 20.5 30.5",
        "/tpo2 1 10 20 30 Camp Alpha",
        "/tpc1 1",
        "/tpb1 1 10 20 30",
        "/tpk1 1",
        "/tpx1 1",
        "/tpr1 1",
        "/tpv1 1",
        "/tpi2 76561198000000001 9f8e7d6c",
        "/ummc1 L 1234 -5678",
        "/ummp1 1 A 1700000000 100 50 -200 3 2 Base Camp",
    };
    bool all_samples_ok = true;
    for (const char* s : kRealSamples) {
        kgreeneye::lines::Split split{};
        const bool got = kgreeneye::lines::plain_split(s, KILN_CHAT_MAX_TEXT, &split);
        const auto enc = kiln::hidden::encode(split.channel, split.data, 1u);
        if (!got || enc.size() != 1 || enc[0] != s) {
            std::printf("  real sample mismatch: %s (got=%d)\n", s, got);
            all_samples_ok = false;
        }
    }
    check(all_samples_ok, "all 23 real mod channel sample lines round-trip byte-for-byte");

    // 9. Exhaustive fuzz biconditional against Kiln's real hidden_lines.h
    uint32_t rng = 0xC0FFEE11u;
    const char* const kAtoms[] = {
        "a", " ", "  ", "~", "~1 ", "~0", "~99 ", "\t", "\n", "\x7f", "\x80", "\xFF", "\xC3\xA9", "\xE2\x98\x83",
        "\xF0\x9F\x9A\x80", "\xED\xA0\x80", "\xC0\xAF", "/qdh1", "RAD1", "0", "!",
    };
    constexpr size_t kAtomCount = sizeof(kAtoms) / sizeof(kAtoms[0]);
    int fuzz_mismatches = 0;
    for (int i = 0; i < 6000; ++i) {
        std::string s;
        if (i < 200) {
            // Stress length boundaries 0..40 and 1018..1030
            const size_t target_len = i < 42 ? static_cast<size_t>(i) : static_cast<size_t>(1018 + (i % 15));
            s.assign(target_len, 'x');
            if (target_len > 2 && (i & 1)) s[target_len > 5 ? 4 : 1] = ' ';
            if (target_len > 0 && (i % 7 == 0)) s.back() = ' ';
            if (target_len > 6 && (i % 11 == 0)) s[5] = '\x80';
        } else {
            const size_t parts = 1 + (next_rng(rng) % 10);
            for (size_t p = 0; p < parts; ++p) {
                const uint32_t r = next_rng(rng);
                if (r % 29 == 0) s.push_back('\0');
                else s.append(kAtoms[r % kAtomCount]);
            }
        }
        kgreeneye::lines::Split split{};
        const bool got = kgreeneye::lines::plain_split(s, KILN_CHAT_MAX_TEXT, &split);
        const bool oracle = kiln_roundtrips_plain(s);
        bool exact = (got == oracle);
        if (got) {
            const auto enc = kiln::hidden::encode(split.channel, split.data, static_cast<uint32_t>(i + 1));
            exact = exact && enc.size() == 1 && enc[0] == s;
        }
        if (!exact) {
            if (fuzz_mismatches < 5)
                std::printf("  fuzz mismatch #%d: got=%d oracle=%d len=%zu\n", i, got, oracle, s.size());
            ++fuzz_mismatches;
        }
    }
    check(fuzz_mismatches == 0, "6000 fuzz inputs match kiln::hidden::encode plain round-trip biconditional");

    // 10. Channel exclusion policy
    const char* excl_why = nullptr;
    check(kgreeneye::lines::channel_excluded("/ummp1", &excl_why) && excl_why && *excl_why,
          "channel /ummp1 is excluded with a reason");
    const char* const kAllowedChannels[] = {
        "DSH1", "RAD1", "/mth1", "/mth2", "/mth3", "/mth4", "/mth5", "/mt1", "/mt2", "/mt3", "/mt4", "/mt5",
        "/mtp1", "/mta1", "/hhh1", "/hhq1", "/hht1", "/qdh1", "/qdk1", "/qdk1+", "/loot",
        "/tph1", "/tph2", "/tph3", "/tpg1", "/tpo2", "/tpc1", "/tpb1", "/tpk1", "/tpx1", "/tpr1", "/tpv1", "/tpi2",
        "/ummc1",
    };
    bool allowed_ok = true;
    for (const char* ch : kAllowedChannels) {
        if (kgreeneye::lines::channel_excluded(ch)) allowed_ok = false;
    }
    check(allowed_ok, "all 22 allowed mod channels pass channel_excluded");

    std::printf("lines_roundtrip_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
