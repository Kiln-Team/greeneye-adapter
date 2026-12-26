// SPDX-License-Identifier: MIT
// Routes hosted Greeneye mods' client-side hidden chat lines (type 255 through ui.dispatchCommand) into kiln.chat's
// hidden_send(owner, channel, data) whenever the wire line stays byte-for-byte identical and no slower for the player.
// Everything else (game calls, Kiln's own sends, non-255 commands, excluded channels, non-plain payloads, any refusal)
// passes on untouched.
#include "lines.h"

#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "services/kiln_chat.h"

#ifdef _WIN32
#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <mutex>
#include <set>

#include "host/greeneye_internal.h"
#include "kiln/wrap.h"
#include "services/kiln_gate_functions.h"
#endif

namespace kgreeneye::lines {
namespace {

// Matches kiln::hidden::valid_channel / printable_utf8 / looks_framed (hidden_lines.h) so plain_split accepts a line
// iff kiln::hidden::encode(channel, data, id) emits exactly one plain line byte-for-byte identical to the original.
bool valid_channel(std::string_view c) noexcept {
    if (c.empty() || c.size() > KILN_CHAT_HIDDEN_MAX_CHANNEL) return false;
    for (char ch : c) {
        const auto b = static_cast<unsigned char>(ch);
        if (b < 0x21 || b > 0x7e) return false;
    }
    return true;
}

bool printable_utf8(std::string_view s) noexcept {
    for (size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) {
            if (b < 0x20 || b == 0x7f) return false;
            ++i;
            continue;
        }
        const size_t n = (b & 0xe0) == 0xc0 ? 2 : (b & 0xf0) == 0xe0 ? 3 : (b & 0xf8) == 0xf0 ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        uint32_t v = b & (0x7fu >> n);
        for (size_t k = 1; k < n; ++k) {
            const auto c = static_cast<unsigned char>(s[i + k]);
            if ((c & 0xc0) != 0x80) return false;
            v = (v << 6) | (c & 0x3fu);
        }
        if ((n == 2 && v < 0x80) || (n == 3 && (v < 0x800 || (v >= 0xd800 && v <= 0xdfff))) ||
            (n == 4 && (v < 0x10000 || v > 0x10ffff)))
            return false;
        i += n;
    }
    return true;
}

bool looks_framed(std::string_view rest) noexcept {
    if (rest.size() < 2 || rest[0] != '~') return false;
    size_t i = 1;
    while (i < rest.size() && rest[i] >= '0' && rest[i] <= '9') ++i;
    return i > 1 && i < rest.size() && rest[i] == ' ';
}

#ifdef _WIN32

constexpr uint8_t kHiddenLineType = 255;

using DispatchFn = void (*)(void* client, void* cmd);

const KilnChatApi* g_chat = nullptr;
const KilnGateFunctionsApi* g_gf = nullptr;
KilnOwner (*g_owner_of)(const std::string& mod_id) = nullptr;
void (*g_log)(const std::string& line) = nullptr;
uint8_t g_cmd_id = 0;
size_t g_len_offset = 0;
size_t g_max_text = 0;
uintptr_t g_dispatch = 0;  // ui.dispatchCommand

DispatchFn g_outer_orig = nullptr;
DispatchFn g_inner_orig = nullptr;
KilnHandle g_outer_handle = 0;
KilnHandle g_inner_handle = 0;

// Depth of calls passing through outer_dispatch on this thread. Keeps inner_dispatch from re-inspecting calls that
// already entered outer_dispatch (game calls, Kiln's own hidden.cpp sends, and fallbacks passing through a mod's
// priority-1 hook on ui.dispatchCommand such as Quick Deposit).
thread_local int t_entered = 0;

std::mutex g_log_mu;
std::set<std::string> g_logged;  // "<mod id> <what>": each thing is said once for each mod

#ifdef GREENEYE_LINES_TEST
std::atomic<uint64_t> g_clock_skew{0};
uint64_t now_ms() noexcept { return GetTickCount64() + g_clock_skew.load(); }
#else
uint64_t now_ms() noexcept { return GetTickCount64(); }
#endif

// Watches that Kiln's queue moves. Kiln sends up to 8 lines a second from the game's UI loop; if it ever takes lines and
// sends none (that loop or the client not where this game build has them), every mod's server part would look absent. So once
// a line of ours has waited this long with nothing sent, the mods' own way is taken until the queue moves again. A line too
// many on the own way costs nothing, a lost one does.
constexpr uint64_t kStuckMs = 5000;

class QueueWatch {
public:
    bool stuck(const KilnChatHiddenStatus& st) {
        std::lock_guard lock(mu_);
        if (waits_ && (!st.waiting || st.sent != sent_)) waits_ = false;
        return waits_ && now_ms() - since_ > kStuckMs;
    }
    // A line went into the queue; `st` is the status from just before.
    void queued(const KilnChatHiddenStatus& st) {
        std::lock_guard lock(mu_);
        if (waits_) return;
        waits_ = true;
        sent_ = st.sent;
        since_ = now_ms();
    }
    void clear() {
        std::lock_guard lock(mu_);
        waits_ = false;
    }

private:
    std::mutex mu_;
    bool waits_ = false;
    uint64_t sent_ = 0, since_ = 0;
};
QueueWatch g_queue;

KilnStr kstr(const char* s) noexcept { return KilnStr{s, s ? std::strlen(s) : 0}; }

struct KeepLastError {
    DWORD saved = GetLastError();
    ~KeepLastError() { SetLastError(saved); }
};

// Out of line so clang-cl's __try without /EHa catches faults inside the read.
__declspec(noinline) void copy_raw(void* dst, const void* src, size_t n) { std::memcpy(dst, src, n); }

bool safe_copy(void* dst, const void* src, size_t n) noexcept {
    if (!n) return true;
    if (!dst || !src) return false;
    __try {
        copy_raw(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

enum class ReadKind { NotHidden, Invalid, Ok };

ReadKind read_hidden_line(const void* cmd, char* out_buf, size_t buf_cap, size_t* out_len, const char** why) noexcept {
    if (!cmd) return ReadKind::NotHidden;
    uint8_t head[2] = {};
    if (!safe_copy(head, cmd, sizeof head)) return ReadKind::NotHidden;
    if (head[0] != g_cmd_id || head[1] != kHiddenLineType) return ReadKind::NotHidden;
    uint16_t len = 0;
    const auto* base = static_cast<const uint8_t*>(cmd);
    if (!safe_copy(&len, base + g_len_offset, sizeof len)) {
        *why = "chat command length could not be read";
        return ReadKind::Invalid;
    }
    if (len == 0) {
        *why = "empty line";
        return ReadKind::Invalid;
    }
    if (len > g_max_text || len > buf_cap) {
        *why = "line exceeds plain chat length";
        return ReadKind::Invalid;
    }
    if (!safe_copy(out_buf, base + 2, len)) {
        *why = "chat command text could not be read";
        return ReadKind::Invalid;
    }
    *out_len = len;
    return ReadKind::Ok;
}

// Logs `line` under the mod's id, the first time only for this mod and `what`. Never throws: a line that is already in
// Kiln's queue must not be sent again because the log had no memory.
void note(const char* mod_id, const std::string& what, const std::string& line) noexcept {
    try {
        {
            std::lock_guard lock(g_log_mu);
            if (!g_logged.insert(std::string(mod_id) + " " + what).second) return;
        }
        if (g_log) g_log(std::string(mod_id) + ": " + line);
    } catch (...) {
    }
}

void note_fallback(const char* mod_id, const std::string& reason) {
    note(mod_id, "fallback", "hidden chat lines stay on the mod's own path (" + reason + ")");
}

std::string status_reason(KilnResult rc, const KilnChatHiddenStatus& st) {
    if (rc != KILN_OK) return "kiln.chat hidden_status failed (" + std::to_string(rc) + ")";
    const size_t n = strnlen(st.client_reason, sizeof st.client_reason);
    if (n > 0) return std::string(st.client_reason, n);
    switch (st.client) {
        case KILN_CHAT_HIDDEN_NOT_IN_GAME: return "not in a world";
        case KILN_CHAT_HIDDEN_REFUSED: return "this server refuses hidden lines";
        case KILN_CHAT_HIDDEN_UNSUPPORTED: return "hidden lines unsupported on this build";
        default: return "kiln.chat hidden lines unavailable";
    }
}

std::string send_reason(KilnResult rc) {
    switch (rc) {
        case KILN_ERR_BUFFER_TOO_SMALL: return "kiln.chat send queue is full";
        case KILN_ERR_UNAVAILABLE: return "kiln.chat hidden_send unavailable";
        case KILN_ERR_REVOKED: return "mod owner revoked";
        case KILN_ERR_INVALID_ARGUMENT: return "kiln.chat refused the line";
        default: return "kiln.chat hidden_send failed (" + std::to_string(rc) + ")";
    }
}

bool try_send(const char* mod_id, const void* cmd) noexcept {
    const KeepLastError keep_err;
    try {
        if (!g_chat) return false;
        char buf[KILN_CHAT_MAX_TEXT];
        size_t len = 0;
        const char* why = nullptr;
        const ReadKind kind = read_hidden_line(cmd, buf, sizeof buf, &len, &why);
        if (kind == ReadKind::NotHidden) return false;
        if (hot::JumpBeforeKiln(g_dispatch)) {
            // Kiln's own call of the function runs that mod's code first, which comes back here as a line of that mod: it
            // would go into Kiln's queue again, and never out.
            note_fallback(mod_id, "a mod has its own jump in front of Kiln's hook of ui.dispatchCommand");
            return false;
        }
        if (kind == ReadKind::Invalid) {
            note_fallback(mod_id, why ? why : "unreadable chat command");
            return false;
        }
        Split split{};
        if (!plain_split(std::string_view(buf, len), g_max_text, &split, &why)) {
            note_fallback(mod_id, why ? why : "line would change in kiln.chat");
            return false;
        }
        if (channel_excluded(split.channel, &why)) {
            const std::string channel(split.channel);
            note(mod_id, channel, "hidden chat lines of " + channel + " stay on the mod's own path (" + why + ")");
            return false;
        }
        KilnChatHiddenStatus st{};
        st.size = sizeof st;
        const KilnResult st_rc = g_chat->hidden_status(&st);
        if (st_rc != KILN_OK || st.client != KILN_CHAT_HIDDEN_WORKS) {
            note_fallback(mod_id, status_reason(st_rc, st));
            return false;
        }
        if (g_queue.stuck(st)) {
            note_fallback(mod_id, "kiln.chat takes lines and sends none");
            return false;
        }
        const KilnOwner owner = g_owner_of ? g_owner_of(std::string(mod_id)) : 0;
        if (!owner) {
            note_fallback(mod_id, "no Kiln owner for mod");
            return false;
        }
        const KilnStr ch{split.channel.data(), split.channel.size()};
        const KilnStr data{split.data.empty() ? "" : split.data.data(), split.data.size()};
        const KilnResult rc = g_chat->hidden_send(owner, ch, data);
        if (rc != KILN_OK) {
            note_fallback(mod_id, send_reason(rc));
            return false;
        }
        g_queue.queued(st);
        note(mod_id, "sent", "hidden chat lines go through kiln.chat");
        return true;
    } catch (...) {
        return false;
    }
}

__declspec(noinline) void forward_outer(void* client, void* cmd) {
    ++t_entered;
    __try {
        if (g_outer_orig) g_outer_orig(client, cmd);
    } __finally {
        --t_entered;
    }
}

// Outermost wrapper (priority INT32_MAX): catches mods that call ui.dispatchCommand at its entry.
__declspec(noinline) void outer_dispatch(void* client, void* cmd) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (const char* mod_id = hot::ModOfAddress(caller)) {
        if (try_send(mod_id, cmd)) return;
    }
    forward_outer(client, cmd);
}

// Inner wrapper (priority 0, NEWEST_FIRST — below Greeneye mods' priority-1 hooks and above Kiln's own subscribers):
// catches a mod that hooks ui.dispatchCommand and sends via its saved continuation (Quick Deposit's SendHiddenLine).
__declspec(noinline) void inner_dispatch(void* client, void* cmd) {
    if (t_entered == 0) {
        const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
        if (const char* mod_id = hot::ModOfAddress(caller)) {
            if (try_send(mod_id, cmd)) return;
        }
    }
    if (g_inner_orig) g_inner_orig(client, cmd);
}

#endif  // _WIN32

}  // namespace

bool plain_split(std::string_view raw, size_t max_line, Split* out, const char** why) noexcept {
    auto fail = [&](const char* reason) {
        if (why) *why = reason;
        return false;
    };
    if (raw.empty()) return fail("empty line");
    if (raw.size() > max_line || raw.size() > KILN_CHAT_MAX_TEXT) return fail("line exceeds plain chat length");
    const size_t space = raw.find(' ');
    const std::string_view channel = space == std::string_view::npos ? raw : raw.substr(0, space);
    const std::string_view data = space == std::string_view::npos ? std::string_view() : raw.substr(space + 1);
    if (!valid_channel(channel)) return fail("channel is not valid for kiln.chat");
    if (space != std::string_view::npos && data.empty()) return fail("trailing space after channel would be dropped");
    if (!printable_utf8(data)) return fail("payload contains control bytes or invalid UTF-8");
    if (looks_framed(data)) return fail("payload starts with Kiln's frame prefix");
    if (out) *out = Split{channel, data};
    if (why) *why = nullptr;
    return true;
}

bool channel_excluded(std::string_view channel, const char** why) noexcept {
    // The Worst Map Mod's shared pin sync (/ummp1) sends at 1 line / 120 ms (8.33/s) for up to 400 pins (800 outbox),
    // faster than kiln.chat's shared 8/s client pace and deep enough to starve other mods or overflow the 128-line
    // per-owner queue. Keep the whole channel on the mod's own path so pin order never mixes.
    if (channel == "/ummp1") {
        if (why) *why = "they come faster than kiln.chat sends";
        return true;
    }
    if (why) *why = nullptr;
    return false;
}

#ifdef _WIN32
namespace {

// Puts both wrappers in. What it returns is why the lines stay as they are; null: they go through Kiln.
const char* install(const Env& env) {
    if (!env.api || !env.functions || !env.self || !env.owner_of) return "Kiln's services are not available";
    if (env.api->size < offsetof(KilnApi, service) + sizeof(env.api->service) || !env.api->feature || !env.api->constant ||
        !env.api->service)
        return "this Kiln is too old";
    if (!env.api->feature(kstr("chat.hidden"))) return "Kiln has no hidden chat lines on this game build";

    int64_t cmd_id = 0, tail = 0;
    if (env.api->constant(kstr("chat/cmd.send_chat"), &cmd_id) != KILN_OK ||
        env.api->constant(kstr("chat/cmd.tail"), &tail) != KILN_OK || cmd_id <= 0 || cmd_id >= 256 || tail < 6 ||
        tail - 4 != static_cast<int64_t>(KILN_CHAT_MAX_TEXT))
        return "Kiln does not know the game's chat command on this game build";

    const auto* chat = static_cast<const KilnChatApi*>(env.api->service(kstr(KILN_CHAT_SERVICE), KILN_CHAT_VERSION));
    if (!chat || chat->header.size < offsetof(KilnChatApi, hidden_status) + sizeof(chat->hidden_status) ||
        !chat->hidden_send || !chat->hidden_status)
        return "this Kiln's kiln.chat sends no hidden lines";

    const wrap::Fn wrap_fn = wrap::find(env.functions);
    KilnGameFuncInfo info{};
    info.size = sizeof info;
    if (!wrap_fn || !env.functions->find || env.functions->find(kstr("ui.dispatchCommand"), &info) != KILN_OK ||
        (info.state != KILN_GF_STATE_RESOLVED && info.state != KILN_GF_STATE_HOOKED) ||
        !(info.modes & (KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE)))
        return "Kiln cannot hook ui.dispatchCommand";

    g_gf = env.functions;
    g_owner_of = env.owner_of;
    g_cmd_id = static_cast<uint8_t>(cmd_id);
    g_len_offset = static_cast<size_t>(tail - 2);
    g_max_text = static_cast<size_t>(tail - 4);
    g_dispatch = info.address;
    g_chat = chat;

    KilnHookOrder outer{};
    outer.size = sizeof outer;
    outer.priority = INT32_MAX;
    outer.label = kstr("greeneye:lines");
    if (wrap_fn(env.self, info.stable_id, &outer, reinterpret_cast<void*>(&outer_dispatch),
                reinterpret_cast<void**>(&g_outer_orig), &g_outer_handle) != KILN_OK) {
        g_chat = nullptr;
        return "Kiln refused the hook on ui.dispatchCommand";
    }

    KilnHookOrder inner{};
    inner.size = sizeof inner;
    inner.priority = 0;
    inner.label = kstr("greeneye:lines-inner");
    inner.flags = KILN_HOOK_NEWEST_FIRST;
    if (wrap_fn(env.self, info.stable_id, &inner, reinterpret_cast<void*>(&inner_dispatch),
                reinterpret_cast<void**>(&g_inner_orig), &g_inner_handle) != KILN_OK &&
        g_log)
        g_log("hidden chat lines: a mod that sends through its own hook keeps its own path (Kiln refused the second hook)");
    return nullptr;
}

}  // namespace
#endif

void start(const Env& env) {
#ifdef _WIN32
    try {
        g_log = env.log;
        if (const char* why = install(env); why && g_log)
            g_log(std::string("hidden chat lines stay on each mod's own path (") + why + ")");
    } catch (...) {
    }
#else
    (void)env;
#endif
}

#ifdef GREENEYE_LINES_TEST
void advance_clock_for_test(uint64_t ms) {
#ifdef _WIN32
    g_clock_skew += ms;
#else
    (void)ms;
#endif
}

void reset_for_test() {
#ifdef _WIN32
    if (g_gf && g_gf->unsubscribe) {
        if (g_inner_handle) g_gf->unsubscribe(g_inner_handle);
        if (g_outer_handle) g_gf->unsubscribe(g_outer_handle);
    }
    g_outer_handle = g_inner_handle = 0;
    g_outer_orig = g_inner_orig = nullptr;
    g_chat = nullptr;
    g_gf = nullptr;
    g_owner_of = nullptr;
    g_log = nullptr;
    g_cmd_id = 0;
    g_len_offset = g_max_text = 0;
    g_dispatch = 0;
    t_entered = 0;
    g_queue.clear();
    std::lock_guard lock(g_log_mu);
    g_logged.clear();
#endif
}
#endif

}  // namespace kgreeneye::lines
