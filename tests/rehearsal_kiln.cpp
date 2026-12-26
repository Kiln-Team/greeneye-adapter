// SPDX-License-Identifier: MIT
// Stand-in Kiln implementation for Greeneye rehearsal.
// Mirrors Kiln's kiln.hooks (v2 + raw_detour_ex + open_module + code_state + read_original),
// kiln.gate.functions (wrap, find_call, wrap_call with linker stub following and restore on unsubscribe),
// kiln.gate (bind_foreign, declare_in_place), kiln.start_guard, and kiln.ui (non-capturing).
#include "rehearsal_kiln.h"

#include <greeneye/jumppatch.h>
#include "kiln_native.h"
#include "services/kiln_chat.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace rehearsal {
namespace {

std::string sv(KilnStr s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string base_name(const std::string& path) {
    const size_t pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::wstring to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

KilnResult copy_text(const std::string& text, char* buf, size_t cap, size_t* out_len) {
    if (out_len) *out_len = text.size();
    if (!buf && cap) return KILN_ERR_INVALID_ARGUMENT;
    if (cap <= text.size()) {
        if (buf && cap) {
            std::memcpy(buf, text.data(), cap - 1);
            buf[cap - 1] = '\0';
        }
        return KILN_ERR_BUFFER_TOO_SMALL;
    }
    std::memcpy(buf, text.data(), text.size());
    buf[text.size()] = '\0';
    return KILN_OK;
}

__declspec(noinline) bool copy_guarded(void* dst, const void* src, size_t n) {
    if (!n) return true;
    __try {
        jumppatch::CopyBytes(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- x64 instruction decoder & trampoline builder ------------------------------------------------

struct Insn {
    size_t len = 0;
    bool valid = false;
    bool rip_rel = false;
    size_t rip_disp_off = 0;
    enum class Branch { None, Rel32Call, Rel32Jmp, Rel32Jcc, Rel8Jmp, Rel8Jcc, Unsupported } branch = Branch::None;
    uint8_t jcc_cc = 0;
    size_t branch_off = 0;
};

Insn decode_x64(const uint8_t* code, size_t max_len) {
    Insn out{};
    if (!code || !max_len) return out;
    const size_t lim = std::min<size_t>(max_len, 15);
    size_t p = 0;

    bool p66 = false, p67 = false, rex_w = false;
    int map = 0;  // 0 = 1-byte, 1 = 0F, 2 = 0F38, 3 = 0F3A
    bool vex = false;

    while (p < lim) {
        const uint8_t b = code[p];
        if (b == 0x66) {
            p66 = true;
            ++p;
        } else if (b == 0x67) {
            p67 = true;
            ++p;
        } else if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 ||
                   b == 0x64 || b == 0x65) {
            ++p;
        } else {
            break;
        }
    }
    if (p >= lim) return out;

    if (code[p] == 0xC5) {
        if (p + 2 >= lim) return out;
        vex = true;
        map = 1;
        p += 2;
    } else if (code[p] == 0xC4) {
        if (p + 3 >= lim) return out;
        vex = true;
        map = code[p + 1] & 0x1F;
        rex_w = (code[p + 2] & 0x80) != 0;
        p += 3;
    } else if (code[p] == 0x62) {
        if (p + 4 >= lim) return out;
        vex = true;
        map = code[p + 1] & 0x07;
        rex_w = (code[p + 2] & 0x80) != 0;
        p += 4;
    } else if ((code[p] & 0xF0) == 0x40) {
        rex_w = (code[p] & 0x08) != 0;
        ++p;
    }
    if (p >= lim) return out;

    uint8_t op = code[p++];
    if (!vex && op == 0x0F) {
        if (p >= lim) return out;
        op = code[p++];
        if (op == 0x38) {
            if (p >= lim) return out;
            map = 2;
            op = code[p++];
        } else if (op == 0x3A) {
            if (p >= lim) return out;
            map = 3;
            op = code[p++];
        } else {
            map = 1;
        }
    }

    auto read_modrm = [&](uint8_t* reg_out) -> bool {
        if (p >= lim) return false;
        const uint8_t m = code[p++];
        const uint8_t mod = (m >> 6) & 3;
        const uint8_t reg = (m >> 3) & 7;
        const uint8_t rm = m & 7;
        if (reg_out) *reg_out = reg;
        if (mod == 3) return true;
        uint8_t disp = 0;
        if (rm == 4) {
            if (p >= lim) return false;
            const uint8_t sib = code[p++];
            if (mod == 0 && (sib & 7) == 5) disp = 4;
        } else if (mod == 0 && rm == 5) {
            if (!p67) {
                out.rip_rel = true;
                out.rip_disp_off = p;
            }
            disp = 4;
        }
        if (mod == 1) disp = 1;
        else if (mod == 2) disp = 4;
        if (p + disp > lim) return false;
        p += disp;
        return true;
    };

    const size_t imm_word = (p66 && !rex_w) ? 2 : 4;
    size_t imm = 0;
    bool has_modrm = false;

    if (map == 0) {
        switch (op) {
            case 0x06: case 0x07: case 0x0E: case 0x16: case 0x17: case 0x1E: case 0x1F:
            case 0x27: case 0x2F: case 0x37: case 0x3F: case 0x60: case 0x61: case 0x62:
            case 0x82: case 0x9A: case 0xC4: case 0xC5: case 0xD4: case 0xD5: case 0xD6: case 0xEA:
                return out;  // invalid in 64-bit mode
            case 0x00: case 0x01: case 0x02: case 0x03:
            case 0x08: case 0x09: case 0x0A: case 0x0B:
            case 0x10: case 0x11: case 0x12: case 0x13:
            case 0x18: case 0x19: case 0x1A: case 0x1B:
            case 0x20: case 0x21: case 0x22: case 0x23:
            case 0x28: case 0x29: case 0x2A: case 0x2B:
            case 0x30: case 0x31: case 0x32: case 0x33:
            case 0x38: case 0x39: case 0x3A: case 0x3B:
            case 0x63: case 0x84: case 0x85: case 0x86: case 0x87:
            case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F:
            case 0xD0: case 0xD1: case 0xD2: case 0xD3:
            case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
            case 0xFE: case 0xFF:
                has_modrm = true;
                break;
            case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C:
            case 0x6A: case 0xA8: case 0xB0: case 0xB1: case 0xB2: case 0xB3:
            case 0xB4: case 0xB5: case 0xB6: case 0xB7: case 0xCD:
            case 0xE4: case 0xE5: case 0xE6: case 0xE7:
                imm = 1;
                break;
            case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D:
            case 0x68: case 0xA9:
                imm = imm_word;
                break;
            case 0x69:
                has_modrm = true;
                imm = imm_word;
                break;
            case 0x6B: case 0x80: case 0x83: case 0xC0: case 0xC1: case 0xC6:
                has_modrm = true;
                imm = 1;
                break;
            case 0x81: case 0xC7:
                has_modrm = true;
                imm = imm_word;
                break;
            case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
            case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
                out.branch = Insn::Branch::Rel8Jcc;
                out.jcc_cc = op & 0x0Fu;
                out.branch_off = p;
                imm = 1;
                break;
            case 0xA0: case 0xA1: case 0xA2: case 0xA3:
                imm = p67 ? 4 : 8;
                break;
            case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
                imm = rex_w ? 8 : (p66 ? 2 : 4);
                break;
            case 0xC2: case 0xCA:
                imm = 2;
                break;
            case 0xC8:
                imm = 3;
                break;
            case 0xE0: case 0xE1: case 0xE2: case 0xE3:
                out.branch = Insn::Branch::Unsupported;
                out.branch_off = p;
                imm = 1;
                break;
            case 0xE8:
                out.branch = Insn::Branch::Rel32Call;
                out.branch_off = p;
                imm = 4;
                break;
            case 0xE9:
                out.branch = Insn::Branch::Rel32Jmp;
                out.branch_off = p;
                imm = 4;
                break;
            case 0xEB:
                out.branch = Insn::Branch::Rel8Jmp;
                out.branch_off = p;
                imm = 1;
                break;
            case 0xF6: case 0xF7: {
                uint8_t reg = 0;
                if (!read_modrm(&reg)) return out;
                if (reg == 0 || reg == 1) imm = (op == 0xF6) ? 1 : imm_word;
                break;
            }
            default:
                // 50..5F, 6C..6F, 90..99, 9B..9F, A4..A7, AA..AF, C3, C9, CB, CC, CE, CF, D7, EC..EF, F1, F4, F5, F8..FD
                break;
        }
    } else if (map == 1) {
        if (op >= 0x80 && op <= 0x8F) {
            out.branch = Insn::Branch::Rel32Jcc;
            out.jcc_cc = op & 0x0Fu;
            out.branch_off = p;
            imm = 4;
        } else if (op == 0x05 || op == 0x06 || op == 0x07 || op == 0x08 || op == 0x09 || op == 0x0B ||
                   (op >= 0x30 && op <= 0x37) || op == 0x77 || op == 0xA0 || op == 0xA1 || op == 0xA2 ||
                   op == 0xA8 || op == 0xA9 || op == 0xAA || (op >= 0xC8 && op <= 0xCF)) {
            has_modrm = false;
        } else {
            has_modrm = true;
            if (op == 0x70 || op == 0x71 || op == 0x72 || op == 0x73 || op == 0xA4 || op == 0xAC || op == 0xBA ||
                op == 0xC2 || op == 0xC4 || op == 0xC5 || op == 0xC6)
                imm = 1;
        }
    } else if (map == 2) {
        has_modrm = true;
    } else if (map == 3) {
        has_modrm = true;
        imm = 1;
    } else {
        // EVEX map 5 / 6
        has_modrm = true;
    }

    if (has_modrm && !read_modrm(nullptr)) return out;
    if (p + imm > lim) return out;
    p += imm;
    out.len = p;
    out.valid = true;
    return out;
}

// ---- Near-slab RWX allocator (within +-1.5 GiB of target so E9 rel32 and RIP-rel always reach) ---

class NearAllocator {
public:
    uint8_t* alloc(uintptr_t near_addr, size_t bytes) {
        const size_t aligned = (bytes + 15u) & ~size_t{15};
        std::lock_guard lock(mu_);
        for (Slab& s : slabs_) {
            if (s.used + aligned > s.cap) continue;
            if (near_addr && !in_range(near_addr, reinterpret_cast<uintptr_t>(s.mem + s.used))) continue;
            uint8_t* p = s.mem + s.used;
            s.used += aligned;
            return p;
        }
        const size_t cap = std::max<size_t>(65536, aligned);
        uint8_t* mem = near_addr
                           ? alloc_within(near_addr, cap, 0x3F000000ull)
                           : static_cast<uint8_t*>(VirtualAlloc(nullptr, cap, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!mem && near_addr) mem = jumppatch::AllocNear(reinterpret_cast<const uint8_t*>(near_addr), cap);
        if (!mem) return nullptr;
        slabs_.push_back({mem, aligned, cap});
        return mem;
    }

private:
    static bool in_range(uintptr_t a, uintptr_t b) {
        const uintptr_t diff = a > b ? a - b : b - a;
        return diff < 0x3F000000ull;  // <= 1 GiB so RIP-relative targets across the entire exe always fit in int32_t
    }
    static uint8_t* alloc_within(uintptr_t center, size_t size, uintptr_t reach) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const uintptr_t gran = si.dwAllocationGranularity;
        const uintptr_t min_a = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
        const uintptr_t max_a = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
        auto try_scan = [&](uintptr_t lo, uintptr_t hi) -> uint8_t* {
            lo = std::max(lo, min_a);
            hi = std::min(hi, max_a);
            MEMORY_BASIC_INFORMATION mbi{};
            for (uintptr_t p = lo; p < hi && VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof mbi);
                 p = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
                if (mbi.State != MEM_FREE) continue;
                const uintptr_t b = (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + gran - 1) & ~(gran - 1);
                const uintptr_t reg_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                if (b < lo || b >= hi || b + size > reg_end || b + size > hi) continue;
                if (void* m = VirtualAlloc(reinterpret_cast<void*>(b), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                    return static_cast<uint8_t*>(m);
            }
            return nullptr;
        };
        // Prefer memory right above `center` first (close to .text and .rdata), then within `reach` below.
        const uintptr_t hi = (center > UINTPTR_MAX - reach) ? UINTPTR_MAX : center + reach;
        if (uint8_t* m = try_scan(center, hi)) return m;
        const uintptr_t lo = center > reach ? center - reach : 0;
        return try_scan(lo, center);
    }
    struct Slab {
        uint8_t* mem = nullptr;
        size_t used = 0;
        size_t cap = 0;
    };
    std::mutex mu_;
    std::vector<Slab> slabs_;
};

// ---- Stand-in Kiln internal state ---------------------------------------------------------------

struct ExecSection {
    uintptr_t start = 0;
    uintptr_t end = 0;
};

struct OpenedModule {
    std::string name;
    std::string path;
    HMODULE hmod = nullptr;
    uintptr_t base = 0;
    size_t image_size = 0;
    uintptr_t code_lo = 0;
    uintptr_t code_hi = 0;
    std::vector<ExecSection> sections;
};

struct RawLink {
    KilnHandle handle = 0;
    KilnOwner owner = 0;
    std::string owner_name;
    std::string label;
    int32_t priority = 0;
    uint32_t flags = 0;
    uint64_t seq = 0;
    void* fn = nullptr;
    uint8_t* cont_stub = nullptr;  // 16B: FF 25 02 00 00 00 90 90 <next_ptr>
    bool live = true;
};

struct TargetSlot {
    uintptr_t address = 0;
    size_t replaced = 0;
    bool in_exe = true;
    bool brought = false;
    bool foreign_before = false;
    bool active_patch = false;
    std::vector<uint8_t> orig_bytes;   // bytes at target right before our patch
    std::vector<uint8_t> patch_bytes;  // exact bytes we wrote at target
    uint8_t* relay = nullptr;          // 16B: FF 25 02 00 00 00 90 90 <head_ptr>
    uint8_t* trampoline = nullptr;
    std::vector<std::unique_ptr<RawLink>> links;
};

struct CallSlot {
    size_t table_index = 0;
    uintptr_t site = 0;
    uintptr_t callee = 0;
    bool patched = false;
    uint8_t orig_bytes[5] = {};
    uint8_t patch_bytes[5] = {};
    uint8_t* relay = nullptr;  // 16B: FF 25 02 00 00 00 90 90 <head_ptr>
    std::vector<std::unique_ptr<RawLink>> links;
};

struct PatchEntry {
    KilnHandle handle = 0;
    KilnOwner owner = 0;
    uintptr_t address = 0;
    std::vector<uint8_t> orig_bytes;
    std::vector<uint8_t> patch_bytes;
    bool active = true;
};

struct TickSub {
    KilnHandle handle = 0;
    KilnOwner owner = 0;
    uint32_t world_kind = 0;
    int32_t phase = 0;
    KilnTickFn fn = nullptr;
    void* user = nullptr;
};

struct State {
    mutable std::mutex mu;
    KilnConfig cfg;
    bool ready = false;
    NearAllocator alloc;

    KilnOwner next_owner = 2;
    KilnHandle next_handle = 100;
    uint64_t next_seq = 1;
    uint64_t code_gen = 1;
    uint32_t links_used = 0;

    std::map<KilnOwner, std::string> owners;
    std::set<KilnOwner> revoked;
    std::map<std::string, KilnOwner> foreign_owners;  // "loader:pkg" -> owner
    std::vector<std::string> revoked_names;

    std::map<std::string, uintptr_t> sym_by_name;
    std::map<uintptr_t, std::string> sym_by_addr;
    std::map<std::string, bool> features;
    std::set<std::string> valid_in_place;  // normalized "reg[*].field" and "reg.field"

    std::map<uint32_t, size_t> func_by_id;
    std::map<std::string, size_t> func_by_name;
    std::map<std::string, size_t> func_by_sym;
    std::map<uintptr_t, size_t> func_by_addr;
    std::map<std::string, size_t> call_by_name;

    std::vector<OpenedModule> opened_modules;
    std::map<uintptr_t, std::unique_ptr<TargetSlot>> targets;
    std::map<uintptr_t, std::unique_ptr<CallSlot>> calls;
    std::map<KilnHandle, uintptr_t> handle_to_target;
    std::map<KilnHandle, uintptr_t> handle_to_call;
    std::map<KilnHandle, uint32_t> gf_handle_to_func;  // wrap handle -> stable_id
    std::map<KilnHandle, KilnHandle> gf_to_hook;       // wrap handle -> raw_detour handle
    std::map<KilnHandle, PatchEntry> patches;

    std::vector<TickSub> tick_subs;
    std::vector<NoteRecord> notes;
    std::vector<InPlaceRecord> in_place;
    std::map<KilnOwner, std::set<std::string>> owner_in_place;
    std::vector<LogLine> logs;
    std::vector<std::string> guarded;
    std::map<uint64_t, std::string> active_guards;
    uint64_t next_guard = 1;

    std::vector<uint8_t> last_state_bytes;
    uintptr_t last_state_addr = 0;

    bool owner_alive_locked(KilnOwner o) const {
        if (o == 0) return true;
        return owners.count(o) > 0 && revoked.count(o) == 0;
    }
    std::string owner_name_locked(KilnOwner o) const {
        if (o == 0) return "kiln";
        auto it = owners.find(o);
        return it == owners.end() ? ("owner:" + std::to_string(o)) : it->second;
    }
    bool in_exe_text(uintptr_t addr, size_t n) const {
        if (!n || addr < cfg.text_base) return false;
        const size_t off = static_cast<size_t>(addr - cfg.text_base);
        return off <= cfg.orig_text.size() && n <= cfg.orig_text.size() - off;
    }
    bool in_opened_module_locked(uintptr_t addr) const {
        for (const OpenedModule& m : opened_modules)
            for (const ExecSection& s : m.sections)
                if (addr >= s.start && addr < s.end) return true;
        return false;
    }
    bool valid_hook_target_locked(uintptr_t addr, bool* is_exe = nullptr) const {
        if (in_exe_text(addr, 1)) {
            if (is_exe) *is_exe = true;
            return true;
        }
        if (in_opened_module_locked(addr)) {
            if (is_exe) *is_exe = false;
            return true;
        }
        return false;
    }
    bool feature_on_locked(const std::string& name) const {
        if (name.empty()) return true;
        auto it = features.find(name);
        return it != features.end() && it->second;
    }
};

State* g_state = nullptr;
thread_local std::string t_last_refusal;

// Writes 16-byte indirect jump stub: FF 25 02 00 00 00 90 90 <uint64_t target>
uint8_t* make_cell_stub(NearAllocator& alloc, uintptr_t near_addr, void* dest) {
    uint8_t* p = alloc.alloc(near_addr, 16);
    if (!p) return nullptr;
    const uint8_t code[8] = {0xFF, 0x25, 0x02, 0x00, 0x00, 0x00, 0x90, 0x90};
    std::memcpy(p, code, 8);
    std::memcpy(p + 8, &dest, 8);
    FlushInstructionCache(GetCurrentProcess(), p, 16);
    return p;
}

void store_cell(uint8_t* stub, void* dest) {
    auto* cell = reinterpret_cast<std::atomic<void*>*>(stub + 8);
    cell->store(dest, std::memory_order_release);
}

void relink_chain(uint8_t* relay, void* fallback, std::vector<std::unique_ptr<RawLink>>& links) {
    std::vector<RawLink*> live;
    for (auto& l : links)
        if (l->live) live.push_back(l.get());
    std::sort(live.begin(), live.end(), [](const RawLink* a, const RawLink* b) {
        if (a->priority != b->priority) return a->priority > b->priority;
        const bool an = (a->flags & KILN_HOOK_NEWEST_FIRST) != 0;
        const bool bn = (b->flags & KILN_HOOK_NEWEST_FIRST) != 0;
        if (an != bn) return an;
        return an ? (a->seq > b->seq) : (a->seq < b->seq);
    });
    void* head = live.empty() ? fallback : live[0]->fn;
    store_cell(relay, head);
    for (size_t i = 0; i < live.size(); ++i) {
        void* next = (i + 1 < live.size()) ? live[i + 1]->fn : fallback;
        store_cell(live[i]->cont_stub, next);
    }
    for (auto& l : links) {
        if (!l->live) store_cell(l->cont_stub, fallback);
    }
}

bool ranges_overlap(uintptr_t a, size_t an, uintptr_t b, size_t bn) {
    return a < b + bn && b < a + an;
}

// Checks whether any other Kiln detour, call wrapper, or patch overlaps [addr, addr+n) (excluding `ignore_addr`).
bool kiln_range_overlaps_locked(const State& s, uintptr_t addr, size_t n, uintptr_t ignore_addr = 0) {
    for (const auto& [ta, ts] : s.targets) {
        if (!ts->active_patch || ta == ignore_addr) continue;
        if (ranges_overlap(addr, n, ta, ts->replaced)) return true;
    }
    for (const auto& [ca, cs] : s.calls) {
        if (!cs->patched || ca == ignore_addr) continue;
        if (ranges_overlap(addr, n, ca, 5)) return true;
    }
    for (const auto& [_, pe] : s.patches) {
        if (!pe.active) continue;
        if (ranges_overlap(addr, n, pe.address, pe.orig_bytes.size())) return true;
    }
    return false;
}

// Checks Kiln's entry_check rule (boot.cpp:961): if target is NOT a .pdata Start/Leaf AND a sigdb symbol names it, refuse.
bool entry_allowed_locked(const State& s, uintptr_t target, std::string* why) {
    if (!s.in_exe_text(target, 1)) return true;
    const EntryKind k = pdata_entry_of(s.cfg.image_base, s.cfg.image_size, s.cfg.orig_text.data(), s.cfg.text_base,
                                       s.cfg.orig_text.size(), target);
    if (k == EntryKind::Start || k == EntryKind::Leaf) return true;
    auto it = s.sym_by_addr.find(target);
    if (it == s.sym_by_addr.end()) return true;
    if (why) *why = it->second + ": not a function entry; Kiln does not detour it there";
    return false;
}

// Follow an optional linker E9 rel32 stub in exe file bytes.
uintptr_t follow_file_stub(const State& s, uintptr_t target) {
    if (!s.in_exe_text(target, 5)) return target;
    const uint8_t* p = s.cfg.orig_text.data() + (target - s.cfg.text_base);
    if (p[0] != 0xE9) return target;
    int32_t d = 0;
    std::memcpy(&d, p + 1, 4);
    return target + 5 + static_cast<intptr_t>(d);
}

// Evaluates Kiln's find_call rules for table call index `idx`.
bool eval_call_locked(const State& s, size_t idx, KilnGameCallPointInfo* info, uintptr_t* out_site = nullptr,
                      uintptr_t* out_callee = nullptr) {
    const TableCall& c = s.cfg.table.calls[idx];
    if (info) {
        const uint32_t sz = info->size;
        std::memset(info, 0, sz);
        info->size = std::min<uint32_t>(sz, sizeof(KilnGameCallPointInfo));
        info->func_id = c.func_id;
        info->call_index = c.call_index;
        info->callee_id = c.callee_id;
        std::strncpy(info->name, c.name.c_str(), sizeof(info->name) - 1);
        std::strncpy(info->display_name, c.display_name.c_str(), sizeof(info->display_name) - 1);
        std::strncpy(info->callee, c.callee.c_str(), sizeof(info->callee) - 1);
    }
    auto fail = [&](const char* reason) {
        if (info) {
            info->available = 0;
            std::strncpy(info->reason, reason, sizeof(info->reason) - 1);
        }
        return false;
    };
    if (!(c.side & KILN_GF_SIDE_CLIENT)) return fail("wrong side");
    if (!s.feature_on_locked(c.capability)) return fail("capability off");
    if (!c.rva) return fail("call symbol not resolved");
    auto fit = s.func_by_id.find(c.func_id);
    auto cit = s.func_by_id.find(c.callee_id);
    if (fit == s.func_by_id.end() || !s.cfg.table.functions[fit->second].rva) return fail("containing function not resolved");
    if (cit == s.func_by_id.end() || !s.cfg.table.functions[cit->second].rva) return fail("callee not resolved");

    const uintptr_t site = s.cfg.image_base + c.rva;
    const uintptr_t func_addr = s.cfg.image_base + s.cfg.table.functions[fit->second].rva;
    const uintptr_t callee_addr = s.cfg.image_base + s.cfg.table.functions[cit->second].rva;
    if (!s.in_exe_text(site, 5)) return fail("call site outside .text");
    if (!pdata_same_function(s.cfg.image_base, s.cfg.image_size, s.cfg.orig_text.data(), s.cfg.text_base,
                             s.cfg.orig_text.size(), func_addr, site))
        return fail("call site is not inside the named function");

    const uint8_t* file_p = s.cfg.orig_text.data() + (site - s.cfg.text_base);
    if (file_p[0] != 0xE8) return fail("bytes at call site are not a call instruction");
    int32_t rel = 0;
    std::memcpy(&rel, file_p + 1, 4);
    const uintptr_t direct = site + 5 + static_cast<intptr_t>(rel);
    if (direct != callee_addr && follow_file_stub(s, direct) != callee_addr)
        return fail("call instruction does not target the named callee");

    // Check live bytes: must match file bytes OR be our own active call wrapper at this exact site.
    uint8_t live[5] = {};
    if (!copy_guarded(live, reinterpret_cast<const void*>(site), 5)) return fail("call site unreadable");
    auto cs_it = s.calls.find(site);
    const bool ours = cs_it != s.calls.end() && cs_it->second->patched;
    if (ours) {
        if (std::memcmp(live, cs_it->second->patch_bytes, 5) != 0) return fail("call site changed by foreign code");
        if (info) {
            uint32_t cnt = 0;
            for (const auto& l : cs_it->second->links) cnt += l->live ? 1u : 0u;
            info->wrappers = cnt;
        }
    } else {
        if (std::memcmp(live, file_p, 5) != 0) return fail("call site already patched");
        if (kiln_range_overlaps_locked(s, site, 5, site)) return fail("call site overlaps an existing hook or patch");
    }
    if (info) info->available = 1;
    if (out_site) *out_site = site;
    if (out_callee) *out_callee = callee_addr;
    return true;
}

// ---- KilnHooksApi callbacks ---------------------------------------------------------------------

uintptr_t KILN_CALL h_image_base() { return g_state ? g_state->cfg.image_base : 0; }
size_t KILN_CALL h_image_size() { return g_state ? g_state->cfg.image_size : 0; }

KilnResult KILN_CALL h_symbol(KilnStr name, uintptr_t* out) {
    if (!g_state || !out || !name.ptr || !name.len) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->sym_by_name.find(sv(name));
    if (it == g_state->sym_by_name.end() || !it->second) return KILN_ERR_NOT_FOUND;
    *out = it->second;
    return KILN_OK;
}

KilnResult KILN_CALL h_constant(KilnStr name, int64_t* out) {
    if (!g_state || !out || !name.ptr) return KILN_ERR_INVALID_ARGUMENT;
    const auto key = std::string_view(name.ptr, name.len);
    for (const auto& [k, v] : g_state->cfg.table.constants) {
        if (k == key) {
            *out = v;
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}
KilnResult KILN_CALL h_scan(KilnStr, uintptr_t*, uint32_t, uint32_t*) { return KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL h_scan_hole(KilnStr, uintptr_t, KilnStr, int64_t*) { return KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL h_load_symbols(KilnOwner, KilnStr, KilnStr, KilnHooksSigSummary*) { return KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL h_unload_symbols(KilnStr) { return KILN_ERR_UNAVAILABLE; }

KilnResult KILN_CALL h_read(uintptr_t addr, void* dst, size_t n) {
    if (!dst || !n) return KILN_ERR_INVALID_ARGUMENT;
    return copy_guarded(dst, reinterpret_cast<const void*>(addr), n) ? KILN_OK : KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL h_write(uintptr_t addr, const void* src, size_t n) {
    if (!src || !n) return KILN_ERR_INVALID_ARGUMENT;
    if (!jumppatch::Write(reinterpret_cast<void*>(addr), src, n)) return KILN_ERR_NOT_FOUND;
    if (g_state) {
        std::lock_guard lock(g_state->mu);
        ++g_state->code_gen;
    }
    return KILN_OK;
}

KilnResult KILN_CALL h_patch(KilnOwner owner, uintptr_t addr, const void* bytes, size_t n, KilnHandle* out) {
    if (!g_state || !bytes || !n || !out) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    PatchEntry pe{};
    pe.handle = g_state->next_handle++;
    pe.owner = owner;
    pe.address = addr;
    pe.orig_bytes.resize(n);
    if (!copy_guarded(pe.orig_bytes.data(), reinterpret_cast<const void*>(addr), n)) return KILN_ERR_NOT_FOUND;
    pe.patch_bytes.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + n);
    if (!jumppatch::Write(reinterpret_cast<void*>(addr), bytes, n)) return KILN_ERR_NOT_FOUND;
    *out = pe.handle;
    g_state->patches.emplace(pe.handle, std::move(pe));
    ++g_state->code_gen;
    return KILN_OK;
}

KilnResult KILN_CALL h_unpatch(KilnHandle h) {
    if (!g_state || !h) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->patches.find(h);
    if (it == g_state->patches.end() || !it->second.active) return KILN_ERR_NOT_FOUND;
    jumppatch::Write(reinterpret_cast<void*>(it->second.address), it->second.orig_bytes.data(),
                     it->second.orig_bytes.size());
    it->second.active = false;
    ++g_state->code_gen;
    return KILN_OK;
}

KilnResult install_raw_impl(KilnOwner owner, uintptr_t target, const KilnHookOrder* order, void* fn, void** original,
                            const uint8_t* prologue, size_t prologue_len, size_t replaced_len, KilnHandle* out) {
    t_last_refusal.clear();
    if (!g_state || !fn || !target) {
        t_last_refusal = "invalid argument";
        return KILN_ERR_INVALID_ARGUMENT;
    }
    const bool is_brought = prologue != nullptr;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) {
        t_last_refusal = "owner revoked";
        return KILN_ERR_REVOKED;
    }

    bool in_exe = false;
    if (is_brought) {
        if (!g_state->in_exe_text(target, replaced_len)) {
            t_last_refusal = "brought prologue target must lie in the game exe .text";
            return KILN_ERR_INVALID_ARGUMENT;
        }
        if (replaced_len < 5 || replaced_len > KILN_HOOKS_PROLOGUE_REPLACED_MAX) {
            t_last_refusal = "replaced_len out of range (5..32)";
            return KILN_HOOKS_ERR_PROLOGUE;
        }
        if (!prologue_len || prologue_len > KILN_HOOKS_PROLOGUE_MAX) {
            t_last_refusal = "prologue_len out of range (1..128)";
            return KILN_HOOKS_ERR_PROLOGUE;
        }
        in_exe = true;
    } else if (!g_state->valid_hook_target_locked(target, &in_exe)) {
        t_last_refusal = "target is not in the exe .text or an opened module";
        return KILN_ERR_INVALID_ARGUMENT;
    }

    std::string entry_why;
    if (in_exe && !entry_allowed_locked(*g_state, target, &entry_why)) {
        t_last_refusal = entry_why;
        return KILN_ERR_UNAVAILABLE;
    }

    auto it = g_state->targets.find(target);
    const bool had_active = it != g_state->targets.end() && it->second->active_patch;

    TargetSlot* slot = nullptr;
    if (!had_active) {
        // Count active targets against targets_cap (512 in real Kiln).
        uint32_t active_targets = 0;
        for (const auto& [_, ts] : g_state->targets)
            if (ts->active_patch) ++active_targets;
        if (active_targets >= g_state->cfg.targets_cap) {
            t_last_refusal = "target cap reached";
            return KILN_ERR_UNAVAILABLE;
        }

        uint8_t live_buf[64] = {};
        if (!copy_guarded(live_buf, reinterpret_cast<const void*>(target), sizeof live_buf)) {
            // Try smaller read near end of section
            std::memset(live_buf, 0, sizeof live_buf);
            if (!copy_guarded(live_buf, reinterpret_cast<const void*>(target), 16)) {
                t_last_refusal = "target unreadable";
                return KILN_ERR_UNAVAILABLE;
            }
        }

        size_t need = 0;
        std::vector<uint8_t> tramp_bytes;
        uint8_t* relay = nullptr;
        uint8_t* tramp = nullptr;
        bool foreign_before = false;

        if (is_brought) {
            // Verify replaced_len lands on an exact instruction boundary in exe file bytes.
            const uint8_t* file_p = g_state->cfg.orig_text.data() + (target - g_state->cfg.text_base);
            size_t off = 0;
            while (off < replaced_len) {
                const size_t l = x64_insn_len(file_p + off, replaced_len - off);
                if (!l) break;
                off += l;
            }
            if (off != replaced_len) {
                t_last_refusal = "replaced_len does not end on an instruction boundary";
                return KILN_HOOKS_ERR_PROLOGUE;
            }
            if (std::memcmp(live_buf, file_p, replaced_len) != 0) {
                t_last_refusal = "live bytes at target differ from the exe file's";
                return KILN_HOOKS_ERR_PROLOGUE;
            }
            if (kiln_range_overlaps_locked(*g_state, target, replaced_len, target)) {
                t_last_refusal = "target overlaps an existing Kiln hook or patch";
                return KILN_HOOKS_ERR_PROLOGUE;
            }
            need = replaced_len;
            relay = make_cell_stub(g_state->alloc, target, nullptr);
            tramp = g_state->alloc.alloc(target, prologue_len + 16);
            if (!relay || !tramp) {
                t_last_refusal = "near allocation failed";
                return KILN_ERR_UNAVAILABLE;
            }
            std::memcpy(tramp, prologue, prologue_len);
            const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
            const uintptr_t back = target + replaced_len;
            std::memcpy(tramp + prologue_len, jmp, 6);
            std::memcpy(tramp + prologue_len + 6, &back, 8);
            FlushInstructionCache(GetCurrentProcess(), tramp, prologue_len + 14);
        } else {
            const DecodedPrologue dp = analyze_prologue(live_buf, sizeof live_buf, 5);
            if (!dp.ok) {
                t_last_refusal = dp.error;
                return KILN_ERR_UNAVAILABLE;
            }
            need = dp.replaced;
            if (kiln_range_overlaps_locked(*g_state, target, need, target)) {
                t_last_refusal = "target overlaps an existing Kiln hook or patch";
                return KILN_ERR_UNAVAILABLE;
            }
            if (in_exe && g_state->in_exe_text(target, need)) {
                const uint8_t* file_p = g_state->cfg.orig_text.data() + (target - g_state->cfg.text_base);
                foreign_before = std::memcmp(live_buf, file_p, need) != 0;
            }
            relay = make_cell_stub(g_state->alloc, target, nullptr);
            tramp = g_state->alloc.alloc(target, 128);
            if (!relay || !tramp) {
                t_last_refusal = "near allocation failed";
                return KILN_ERR_UNAVAILABLE;
            }
            const size_t tlen = build_trampoline(target, live_buf, need, tramp, 128);
            if (!tlen) {
                t_last_refusal = "could not relocate prologue into trampoline";
                return KILN_ERR_UNAVAILABLE;
            }
            FlushInstructionCache(GetCurrentProcess(), tramp, tlen);
        }

        // Verify relay is within +-2 GiB for E9 rel32; else fall back to 14-byte FF25 only if no IP-rel.
        const int64_t rel64 = static_cast<int64_t>(reinterpret_cast<uintptr_t>(relay)) - static_cast<int64_t>(target + 5);
        std::vector<uint8_t> patch(need, 0x90);
        if (rel64 >= INT32_MIN && rel64 <= INT32_MAX) {
            patch[0] = 0xE9;
            const int32_t rel32 = static_cast<int32_t>(rel64);
            std::memcpy(patch.data() + 1, &rel32, 4);
        } else {
            t_last_refusal = "near relay out of E9 range";
            return KILN_ERR_UNAVAILABLE;
        }

        store_cell(relay, tramp);
        if (!jumppatch::Write(reinterpret_cast<void*>(target), patch.data(), patch.size())) {
            t_last_refusal = "could not write detour bytes";
            return KILN_ERR_UNAVAILABLE;
        }

        auto ts = std::make_unique<TargetSlot>();
        ts->address = target;
        ts->replaced = need;
        ts->in_exe = in_exe;
        ts->brought = is_brought;
        ts->foreign_before = foreign_before;
        ts->active_patch = true;
        ts->orig_bytes.assign(live_buf, live_buf + need);
        ts->patch_bytes = std::move(patch);
        ts->relay = relay;
        ts->trampoline = tramp;
        slot = ts.get();
        g_state->targets[target] = std::move(ts);
    } else {
        slot = it->second.get();
    }

    // Replace existing live raw link with same `fn` on this target (Kiln's rule).
    for (auto& existing : slot->links) {
        if (existing->live && existing->fn == fn) {
            existing->live = false;
            g_state->handle_to_target.erase(existing->handle);
        }
    }

    auto link = std::make_unique<RawLink>();
    link->handle = g_state->next_handle++;
    link->owner = owner;
    link->owner_name = g_state->owner_name_locked(owner);
    if (order && order->size >= offsetof(KilnHookOrder, after) + sizeof(KilnStr)) {
        link->priority = order->priority;
        link->label = sv(order->label);
    }
    if (order && order->size >= offsetof(KilnHookOrder, flags) + sizeof(uint32_t)) link->flags = order->flags;
    link->seq = g_state->next_seq++;
    link->fn = fn;
    link->cont_stub = make_cell_stub(g_state->alloc, 0, slot->trampoline);
    if (!link->cont_stub) return KILN_ERR_UNAVAILABLE;

    void* cont = link->cont_stub;
    const KilnHandle h = link->handle;
    slot->links.push_back(std::move(link));
    g_state->handle_to_target[h] = target;
    ++g_state->links_used;
    ++g_state->code_gen;

    relink_chain(slot->relay, slot->trampoline, slot->links);
    if (original) *original = cont;
    if (out) *out = h;
    return KILN_OK;
}

KilnResult KILN_CALL h_raw_detour(KilnOwner owner, uintptr_t target, const KilnHookOrder* order, void* fn,
                                  void** original, KilnHandle* out) {
    return install_raw_impl(owner, target, order, fn, original, nullptr, 0, 0, out);
}

KilnResult KILN_CALL h_raw_detour_ex(KilnOwner owner, uintptr_t target, const KilnHookOrder* order, void* fn,
                                     void** original, const void* prologue, size_t prologue_len, size_t replaced_len,
                                     KilnHandle* out) {
    if (!prologue) {
        t_last_refusal = "prologue is null";
        return KILN_ERR_INVALID_ARGUMENT;
    }
    return install_raw_impl(owner, target, order, fn, original, static_cast<const uint8_t*>(prologue), prologue_len,
                            replaced_len, out);
}

void maybe_restore_brought_locked(State& s, TargetSlot& slot) {
    if (!slot.brought || !slot.active_patch) return;
    for (const auto& l : slot.links)
        if (l->live) return;
    // Last link on a brought-prologue detour is gone: restore original exe bytes (kiln_hooks.h spec).
    jumppatch::Write(reinterpret_cast<void*>(slot.address), slot.orig_bytes.data(), slot.orig_bytes.size());
    slot.active_patch = false;
    ++s.code_gen;
}

KilnResult revoke_hook_locked(State& s, KilnHandle h) {
    if (auto pit = s.patches.find(h); pit != s.patches.end() && pit->second.active) {
        jumppatch::Write(reinterpret_cast<void*>(pit->second.address), pit->second.orig_bytes.data(),
                         pit->second.orig_bytes.size());
        pit->second.active = false;
        ++s.code_gen;
        return KILN_OK;
    }
    auto it = s.handle_to_target.find(h);
    if (it == s.handle_to_target.end()) return KILN_ERR_NOT_FOUND;
    const uintptr_t target = it->second;
    s.handle_to_target.erase(it);
    auto tit = s.targets.find(target);
    if (tit == s.targets.end()) return KILN_ERR_NOT_FOUND;
    for (auto& l : tit->second->links) {
        if (l->handle == h) {
            l->live = false;
            break;
        }
    }
    relink_chain(tit->second->relay, tit->second->trampoline, tit->second->links);
    maybe_restore_brought_locked(s, *tit->second);
    ++s.code_gen;
    return KILN_OK;
}

KilnResult KILN_CALL h_revoke(KilnHandle h) {
    if (!g_state || !h) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    return revoke_hook_locked(*g_state, h);
}

KilnResult KILN_CALL h_revoke_owner(KilnOwner owner) {
    if (!g_state || !owner) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    std::vector<KilnHandle> to_revoke;
    for (const auto& [h, addr] : g_state->handle_to_target) {
        auto tit = g_state->targets.find(addr);
        if (tit == g_state->targets.end()) continue;
        for (const auto& l : tit->second->links)
            if (l->handle == h && l->owner == owner && l->live) to_revoke.push_back(h);
    }
    for (const auto& [h, pe] : g_state->patches)
        if (pe.active && pe.owner == owner) to_revoke.push_back(h);
    for (KilnHandle h : to_revoke) revoke_hook_locked(*g_state, h);
    return KILN_OK;
}

KilnResult KILN_CALL h_stats(KilnHooksStats* out) {
    if (!g_state || !out || out->size < offsetof(KilnHooksStats, raw_links)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    const uint32_t sz = out->size;
    std::memset(out, 0, sz);
    out->size = sz;
    uint32_t targets = 0, handlers = 0, foreign_before = 0, patches = 0;
    for (const auto& [_, ts] : g_state->targets) {
        if (!ts->active_patch) continue;
        ++targets;
        if (ts->foreign_before) ++foreign_before;
        for (const auto& l : ts->links) handlers += l->live ? 1u : 0u;
    }
    for (const auto& [_, pe] : g_state->patches) patches += pe.active ? 1u : 0u;
    out->detour_targets = targets;
    out->handlers = handlers;
    out->patches = patches;
    if (sz >= offsetof(KilnHooksStats, targets) + sizeof(uint32_t)) {
        out->raw_links = handlers;
        out->foreign_before = foreign_before;
        out->targets = targets;
    }
    if (sz >= offsetof(KilnHooksStats, links_cap) + sizeof(uint32_t)) {
        out->links_used = g_state->links_used;
        out->links_cap = 65536u;
    }
    if (sz >= offsetof(KilnHooksStats, targets_cap) + sizeof(uint32_t)) {
        out->targets_cap = g_state->cfg.targets_cap;
    }
    return KILN_OK;
}

KilnResult KILN_CALL h_read_original(uintptr_t address, void* out, size_t size) {
    if (!g_state || !out || !size || size > KILN_HOOKS_CODE_RANGE_MAX) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->in_exe_text(address, size)) return KILN_ERR_INVALID_ARGUMENT;
    const size_t off = static_cast<size_t>(address - g_state->cfg.text_base);
    std::memcpy(out, g_state->cfg.orig_text.data() + off, size);
    return KILN_OK;
}

KilnResult KILN_CALL h_code_state(uintptr_t address, size_t size, uint32_t* state, uint64_t* generation) {
    if (!g_state || !state || !generation || !size || size > KILN_HOOKS_CODE_RANGE_MAX) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->in_exe_text(address, size)) return KILN_ERR_INVALID_ARGUMENT;

    std::vector<uint8_t> live1(size), live2(size);
    if (!copy_guarded(live1.data(), reinterpret_cast<const void*>(address), size) ||
        !copy_guarded(live2.data(), reinterpret_cast<const void*>(address), size) || live1 != live2) {
        *state = KILN_CODE_UNKNOWN;
        *generation = ++g_state->code_gen;
        return KILN_OK;
    }

    const size_t off = static_cast<size_t>(address - g_state->cfg.text_base);
    const uint8_t* file_p = g_state->cfg.orig_text.data() + off;

    uint32_t st = KILN_CODE_ORIGINAL;
    if (std::memcmp(live1.data(), file_p, size) != 0) {
        // Check if every differing byte is explained by a non-foreign-before Kiln detour, call wrapper, or patch.
        bool all_managed = true;
        for (size_t i = 0; i < size && all_managed; ++i) {
            if (live1[i] == file_p[i]) continue;
            const uintptr_t baddr = address + i;
            bool covered = false;
            for (const auto& [ta, ts] : g_state->targets) {
                if (!ts->active_patch || baddr < ta || baddr >= ta + ts->replaced) continue;
                if (!ts->foreign_before && ts->patch_bytes[baddr - ta] == live1[i]) covered = true;
                break;
            }
            if (!covered) {
                for (const auto& [ca, cs] : g_state->calls) {
                    if (!cs->patched || baddr < ca || baddr >= ca + 5) continue;
                    if (cs->patch_bytes[baddr - ca] == live1[i]) covered = true;
                    break;
                }
            }
            if (!covered) {
                for (const auto& [_, pe] : g_state->patches) {
                    if (!pe.active || baddr < pe.address || baddr >= pe.address + pe.patch_bytes.size()) continue;
                    if (pe.patch_bytes[baddr - pe.address] == live1[i]) covered = true;
                    break;
                }
            }
            if (!covered) all_managed = false;
        }
        st = all_managed ? KILN_CODE_MANAGED : KILN_CODE_FOREIGN;
    }

    if (g_state->last_state_addr != address || g_state->last_state_bytes != live1) {
        g_state->last_state_addr = address;
        g_state->last_state_bytes = std::move(live1);
        ++g_state->code_gen;
    }
    *state = st;
    *generation = g_state->code_gen;
    return KILN_OK;
}

KilnResult KILN_CALL h_open_module(KilnOwner owner, KilnStr name, KilnHooksModule* out) {
    if (!g_state || !name.ptr || !name.len || !out || out->size < sizeof(KilnHooksModule))
        return KILN_ERR_INVALID_ARGUMENT;
    const std::string raw_name = sv(name);
    const std::string leaf = lower_ascii(base_name(raw_name));
    if (leaf.empty()) return KILN_ERR_INVALID_ARGUMENT;
    if (leaf.rfind("kiln-", 0) == 0 || leaf == "kiln.dll" || leaf == "rehearsal.dll") return KILN_ERR_UNAVAILABLE;

    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;

    const std::wstring wname = to_wide(raw_name);
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, wname.c_str(), &mod) || !mod) return KILN_ERR_NOT_FOUND;

    wchar_t full_buf[1024] = {};
    const DWORD fn = GetModuleFileNameW(mod, full_buf, 1024);
    const std::string full_path = fn ? to_utf8(std::wstring(full_buf, fn)) : raw_name;
    const std::string actual_leaf = lower_ascii(base_name(full_path));
    if (actual_leaf.rfind("kiln-", 0) == 0 || actual_leaf == "kiln.dll" || actual_leaf == "rehearsal.dll")
        return KILN_ERR_UNAVAILABLE;

    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    if (!copy_guarded(&dos, base, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        !copy_guarded(&nt, base + dos.e_lfanew, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE)
        return KILN_ERR_INVALID_ARGUMENT;

    const auto* sec = reinterpret_cast<const IMAGE_SECTION_HEADER*>(
        base + dos.e_lfanew + offsetof(IMAGE_NT_HEADERS, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader);
    std::vector<ExecSection> execs;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (uint16_t i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER s{};
        if (!copy_guarded(&s, sec + i, sizeof s)) break;
        if (!(s.Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const size_t vsz = std::max<size_t>(s.Misc.VirtualSize, s.SizeOfRawData);
        if (!vsz) continue;
        const uintptr_t a = reinterpret_cast<uintptr_t>(base) + s.VirtualAddress;
        execs.push_back({a, a + vsz});
        lo = std::min(lo, a);
        hi = std::max(hi, a + vsz);
    }
    if (execs.empty()) return KILN_ERR_INVALID_ARGUMENT;

    const bool is_game = reinterpret_cast<uintptr_t>(mod) == g_state->cfg.image_base;
    bool already = false;
    for (const OpenedModule& m : g_state->opened_modules)
        if (m.base == reinterpret_cast<uintptr_t>(mod)) already = true;
    if (!already && !is_game) {
        g_state->opened_modules.push_back(
            {actual_leaf, full_path, mod, reinterpret_cast<uintptr_t>(mod), nt.OptionalHeader.SizeOfImage, lo, hi, execs});
    }

    const uint32_t sz = out->size;
    std::memset(out, 0, sz);
    out->size = sizeof(KilnHooksModule);
    out->flags = is_game ? KILN_HOOKS_MODULE_GAME : KILN_HOOKS_MODULE_PINNED;
    out->base = reinterpret_cast<uintptr_t>(mod);
    out->image_size = nt.OptionalHeader.SizeOfImage;
    out->code_lo = lo;
    out->code_hi = hi;
    out->code_sections = static_cast<uint32_t>(execs.size());
    return KILN_OK;
}

KilnResult KILN_CALL h_note_owned(KilnOwner owner, uintptr_t addr, const void* before, const void* after, size_t n,
                                  uint32_t removal, KilnStr source) {
    if (!g_state || !owner || !before || !after || !n || n > 4096 || removal > KILN_GATE_REMOVAL_KEEP)
        return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    g_state->notes.push_back({owner, g_state->owner_name_locked(owner), addr, n, sv(source)});
    return KILN_OK;
}

KilnResult KILN_CALL h_last_refusal(char* buf, size_t cap, size_t* len) { return copy_text(t_last_refusal, buf, cap, len); }

KilnResult KILN_CALL h_write_owned(KilnOwner owner, uintptr_t addr, const void* src, size_t n) {
    if (!g_state || !owner || !src || !n) return KILN_ERR_INVALID_ARGUMENT;
    {
        std::lock_guard lock(g_state->mu);
        if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    }
    return h_write(addr, src, n);
}

KilnResult KILN_CALL h_read_owned(KilnOwner owner, uintptr_t addr, void* dst, size_t n) {
    if (!g_state || !owner || !dst || !n || n > 1024u * 1024u) return KILN_ERR_INVALID_ARGUMENT;
    {
        std::lock_guard lock(g_state->mu);
        if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    }
    return h_read(addr, dst, n);
}

// ---- KilnGateFunctionsApi callbacks -------------------------------------------------------------

void fill_func_info_locked(const State& s, const TableFunc& f, KilnGameFuncInfo* out) {
    const uint32_t sz = out->size;
    std::memset(out, 0, sz);
    out->size = std::min<uint32_t>(sz, sizeof(KilnGameFuncInfo));
    out->stable_id = f.stable_id;
    out->side = f.side;
    out->thread = f.thread;
    out->stability = f.stability;
    out->modes = f.modes;
    out->state = f.state;
    out->rva = f.rva;
    out->address = f.rva ? (s.cfg.image_base + f.rva) : 0;
    std::strncpy(out->id, f.id.c_str(), sizeof(out->id) - 1);
    std::strncpy(out->symbol, f.symbol.c_str(), sizeof(out->symbol) - 1);
    std::strncpy(out->capability, f.capability.c_str(), sizeof(out->capability) - 1);
    std::strncpy(out->display_name, f.display_name.c_str(), sizeof(out->display_name) - 1);
}

KilnResult KILN_CALL gf_find(KilnStr id, KilnGameFuncInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_name.find(sv(id));
    if (it == g_state->func_by_name.end()) return KILN_ERR_NOT_FOUND;
    fill_func_info_locked(*g_state, g_state->cfg.table.functions[it->second], out);
    return KILN_OK;
}

KilnResult KILN_CALL gf_find_by_symbol(KilnStr sym, KilnGameFuncInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_sym.find(sv(sym));
    if (it == g_state->func_by_sym.end()) return KILN_ERR_NOT_FOUND;
    fill_func_info_locked(*g_state, g_state->cfg.table.functions[it->second], out);
    return KILN_OK;
}

KilnResult KILN_CALL gf_info(uint32_t stable_id, KilnGameFuncInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_id.find(stable_id);
    if (it == g_state->func_by_id.end()) return KILN_ERR_NOT_FOUND;
    fill_func_info_locked(*g_state, g_state->cfg.table.functions[it->second], out);
    return KILN_OK;
}

uint32_t KILN_CALL gf_count() {
    if (!g_state) return 0;
    std::lock_guard lock(g_state->mu);
    return static_cast<uint32_t>(g_state->cfg.table.functions.size());
}

KilnResult KILN_CALL gf_at(uint32_t index, KilnGameFuncInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnGameFuncInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (index >= g_state->cfg.table.functions.size()) return KILN_ERR_NOT_FOUND;
    fill_func_info_locked(*g_state, g_state->cfg.table.functions[index], out);
    return KILN_OK;
}

uint32_t KILN_CALL gf_state(uint32_t stable_id) {
    if (!g_state) return KILN_GF_STATE_UNRESOLVED;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_id.find(stable_id);
    return it == g_state->func_by_id.end() ? KILN_GF_STATE_UNRESOLVED : g_state->cfg.table.functions[it->second].state;
}

uintptr_t KILN_CALL gf_address(uint32_t stable_id) {
    if (!g_state) return 0;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_id.find(stable_id);
    if (it == g_state->func_by_id.end()) return 0;
    const TableFunc& f = g_state->cfg.table.functions[it->second];
    return (f.state == KILN_GF_STATE_RESOLVED || f.state == KILN_GF_STATE_HOOKED) && f.rva
               ? (g_state->cfg.image_base + f.rva)
               : 0;
}

KilnResult KILN_CALL gf_resolve_address(uintptr_t addr, char* buf, size_t cap, size_t* out_len) {
    if (!g_state) return KILN_ERR_NOT_FOUND;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->func_by_addr.find(addr);
    if (it == g_state->func_by_addr.end()) return KILN_ERR_NOT_FOUND;
    return copy_text(g_state->cfg.table.functions[it->second].id, buf, cap, out_len);
}

// The adapter only uses the direct (zero flags) form. No game address is ever invoked here.
thread_local bool client_tick = false;
KilnResult KILN_CALL gf_prepare_call(KilnOwner owner, uint32_t id, int32_t, uint32_t flags, uintptr_t* out) {
    if (!g_state || !out) return KILN_ERR_INVALID_ARGUMENT;
    *out = 0;
    if (flags) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    auto it = g_state->func_by_id.find(id);
    if (it == g_state->func_by_id.end()) return KILN_ERR_NOT_FOUND;
    const auto& f = g_state->cfg.table.functions[it->second];
    if (!(f.modes & KILN_GF_MODE_CALL)) return KILN_GF_ERR_MODE_DENIED;
    if (!(f.side & KILN_GF_SIDE_CLIENT)) return KILN_GF_ERR_WRONG_SIDE;
    if (f.thread != KILN_GF_THREAD_ANY && !(client_tick && f.thread == KILN_GF_THREAD_CLIENT_MAIN))
        return KILN_ERR_WRONG_THREAD;
    if (!f.rva || !g_state->feature_on_locked(f.capability) ||
        (f.state != KILN_GF_STATE_RESOLVED && f.state != KILN_GF_STATE_HOOKED))
        return KILN_ERR_UNAVAILABLE;
    *out = g_state->cfg.image_base + f.rva;
    return KILN_OK;
}

KilnResult KILN_CALL gf_wrap(KilnOwner owner, uint32_t stable_id, const KilnHookOrder* order, void* fn, void** original,
                             KilnHandle* out) {
    if (!g_state || !fn) return KILN_ERR_INVALID_ARGUMENT;
    uintptr_t target = 0;
    {
        std::lock_guard lock(g_state->mu);
        if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
        auto it = g_state->func_by_id.find(stable_id);
        if (it == g_state->func_by_id.end()) return KILN_ERR_NOT_FOUND;
        const TableFunc& f = g_state->cfg.table.functions[it->second];
        if (!(f.side & KILN_GF_SIDE_CLIENT)) return KILN_GF_ERR_WRONG_SIDE;
        if (!(f.modes & (KILN_GF_MODE_BEFORE | KILN_GF_MODE_AFTER | KILN_GF_MODE_OVERRIDE)))
            return KILN_GF_ERR_MODE_DENIED;
        if ((f.state != KILN_GF_STATE_RESOLVED && f.state != KILN_GF_STATE_HOOKED) || !f.rva) return KILN_ERR_UNAVAILABLE;
        if (!g_state->feature_on_locked(f.capability)) return KILN_ERR_UNAVAILABLE;
        target = g_state->cfg.image_base + f.rva;
    }
    KilnHandle hook_h = 0;
    const KilnResult rc = h_raw_detour(owner, target, order, fn, original, &hook_h);
    if (rc != KILN_OK) return rc;
    std::lock_guard lock(g_state->mu);
    const KilnHandle gf_h = g_state->next_handle++;
    g_state->gf_handle_to_func[gf_h] = stable_id;
    g_state->gf_to_hook[gf_h] = hook_h;
    if (out) *out = gf_h;
    return KILN_OK;
}

KilnResult KILN_CALL gf_find_call(KilnStr name, KilnGameCallPointInfo* out) {
    if (!g_state || !name.ptr || !name.len || !out || out->size < sizeof(KilnGameCallPointInfo))
        return KILN_ERR_INVALID_ARGUMENT;
    const std::string sname = sv(name);
    if (sname.find('#') == std::string::npos) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->call_by_name.find(sname);
    if (it == g_state->call_by_name.end()) return KILN_ERR_NOT_FOUND;
    eval_call_locked(*g_state, it->second, out);
    return KILN_OK;
}

KilnResult KILN_CALL gf_call_at(uint32_t stable_id, uint32_t index, KilnGameCallPointInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnGameCallPointInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    for (size_t i = 0; i < g_state->cfg.table.calls.size(); ++i) {
        const TableCall& c = g_state->cfg.table.calls[i];
        if (c.func_id == stable_id && c.call_index == index) {
            eval_call_locked(*g_state, i, out);
            return KILN_OK;
        }
    }
    return KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL gf_wrap_call(KilnOwner owner, KilnStr name, const KilnHookOrder* order, void* fn, void** original,
                                  KilnHandle* out) {
    if (!g_state || !fn || !name.ptr || !name.len) return KILN_ERR_INVALID_ARGUMENT;
    const std::string sname = sv(name);
    if (sname.find('#') == std::string::npos) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    auto it = g_state->call_by_name.find(sname);
    if (it == g_state->call_by_name.end()) return KILN_ERR_NOT_FOUND;
    const TableCall& c = g_state->cfg.table.calls[it->second];
    if (!(c.side & KILN_GF_SIDE_CLIENT)) return KILN_GF_ERR_WRONG_SIDE;

    uintptr_t site = 0, callee = 0;
    KilnGameCallPointInfo info{};
    info.size = sizeof info;
    if (!eval_call_locked(*g_state, it->second, &info, &site, &callee)) return KILN_ERR_UNAVAILABLE;

    CallSlot* cs = nullptr;
    auto cit = g_state->calls.find(site);
    if (cit == g_state->calls.end() || !cit->second->patched) {
        uint8_t* relay = make_cell_stub(g_state->alloc, site, reinterpret_cast<void*>(callee));
        if (!relay) return KILN_ERR_UNAVAILABLE;
        const int64_t rel64 = static_cast<int64_t>(reinterpret_cast<uintptr_t>(relay)) - static_cast<int64_t>(site + 5);
        if (rel64 < INT32_MIN || rel64 > INT32_MAX) return KILN_ERR_UNAVAILABLE;
        uint8_t patch[5];
        patch[0] = 0xE8;
        const int32_t rel32 = static_cast<int32_t>(rel64);
        std::memcpy(patch + 1, &rel32, 4);

        auto fresh = std::make_unique<CallSlot>();
        fresh->table_index = it->second;
        fresh->site = site;
        fresh->callee = callee;
        std::memcpy(fresh->orig_bytes, g_state->cfg.orig_text.data() + (site - g_state->cfg.text_base), 5);
        std::memcpy(fresh->patch_bytes, patch, 5);
        fresh->relay = relay;
        if (!jumppatch::Write(reinterpret_cast<void*>(site), patch, 5)) return KILN_ERR_UNAVAILABLE;
        fresh->patched = true;
        cs = fresh.get();
        g_state->calls[site] = std::move(fresh);
    } else {
        cs = cit->second.get();
    }

    for (auto& existing : cs->links) {
        if (existing->live && existing->fn == fn) {
            existing->live = false;
            g_state->handle_to_call.erase(existing->handle);
        }
    }

    auto link = std::make_unique<RawLink>();
    link->handle = g_state->next_handle++;
    link->owner = owner;
    link->owner_name = g_state->owner_name_locked(owner);
    if (order && order->size >= offsetof(KilnHookOrder, after) + sizeof(KilnStr)) {
        link->priority = order->priority;
        link->label = sv(order->label);
    }
    if (order && order->size >= offsetof(KilnHookOrder, flags) + sizeof(uint32_t)) link->flags = order->flags;
    link->seq = g_state->next_seq++;
    link->fn = fn;
    link->cont_stub = make_cell_stub(g_state->alloc, 0, reinterpret_cast<void*>(callee));
    if (!link->cont_stub) return KILN_ERR_UNAVAILABLE;

    void* cont = link->cont_stub;
    const KilnHandle h = link->handle;
    cs->links.push_back(std::move(link));
    g_state->handle_to_call[h] = site;
    ++g_state->code_gen;

    relink_chain(cs->relay, reinterpret_cast<void*>(callee), cs->links);
    if (original) *original = cont;
    if (out) *out = h;
    return KILN_OK;
}

KilnResult gf_unsubscribe_locked(State& s, KilnHandle h) {
    if (auto wit = s.gf_to_hook.find(h); wit != s.gf_to_hook.end()) {
        const KilnHandle hook_h = wit->second;
        s.gf_to_hook.erase(wit);
        s.gf_handle_to_func.erase(h);
        return revoke_hook_locked(s, hook_h);
    }
    if (auto cit = s.handle_to_call.find(h); cit != s.handle_to_call.end()) {
        const uintptr_t site = cit->second;
        s.handle_to_call.erase(cit);
        auto cs_it = s.calls.find(site);
        if (cs_it == s.calls.end()) return KILN_ERR_NOT_FOUND;
        CallSlot& cs = *cs_it->second;
        for (auto& l : cs.links)
            if (l->handle == h) l->live = false;
        relink_chain(cs.relay, reinterpret_cast<void*>(cs.callee), cs.links);
        bool any = false;
        for (const auto& l : cs.links) any |= l->live;
        if (!any && cs.patched) {
            jumppatch::Write(reinterpret_cast<void*>(cs.site), cs.orig_bytes, 5);
            cs.patched = false;
        }
        ++s.code_gen;
        return KILN_OK;
    }
    return KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL gf_unsubscribe(KilnHandle h) {
    if (!g_state || !h) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    return gf_unsubscribe_locked(*g_state, h);
}

uint32_t KILN_CALL gf_revoke_owner(KilnOwner owner) {
    if (!g_state || !owner) return 0;
    std::lock_guard lock(g_state->mu);
    std::vector<KilnHandle> hs;
    for (const auto& [h, site] : g_state->handle_to_call) {
        auto cs_it = g_state->calls.find(site);
        if (cs_it == g_state->calls.end()) continue;
        for (const auto& l : cs_it->second->links)
            if (l->handle == h && l->owner == owner && l->live) hs.push_back(h);
    }
    for (const auto& [gf_h, hook_h] : g_state->gf_to_hook) {
        auto tit = g_state->handle_to_target.find(hook_h);
        if (tit == g_state->handle_to_target.end()) continue;
        auto slot_it = g_state->targets.find(tit->second);
        if (slot_it == g_state->targets.end()) continue;
        for (const auto& l : slot_it->second->links)
            if (l->handle == hook_h && l->owner == owner && l->live) hs.push_back(gf_h);
    }
    for (KilnHandle h : hs) gf_unsubscribe_locked(*g_state, h);
    return static_cast<uint32_t>(hs.size());
}

KilnResult KILN_CALL gf_call_link(KilnStr name, uint32_t index, KilnGameCallPointLink* out) {
    if (!g_state || !name.ptr || !name.len || !out || out->size < sizeof(KilnGameCallPointLink))
        return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->call_by_name.find(sv(name));
    if (it == g_state->call_by_name.end()) return KILN_ERR_NOT_FOUND;
    const uintptr_t site = g_state->cfg.image_base + g_state->cfg.table.calls[it->second].rva;
    auto cs_it = g_state->calls.find(site);
    if (cs_it == g_state->calls.end()) return KILN_ERR_NOT_FOUND;
    std::vector<const RawLink*> live;
    for (const auto& l : cs_it->second->links)
        if (l->live) live.push_back(l.get());
    if (index >= live.size()) return KILN_ERR_NOT_FOUND;
    const RawLink* l = live[index];
    std::memset(out, 0, sizeof(KilnGameCallPointLink));
    out->size = sizeof(KilnGameCallPointLink);
    out->priority = l->priority;
    out->newest_first = (l->flags & KILN_HOOK_NEWEST_FIRST) ? 1u : 0u;
    out->handle = l->handle;
    std::strncpy(out->owner, l->owner_name.c_str(), sizeof(out->owner) - 1);
    std::strncpy(out->label, l->label.c_str(), sizeof(out->label) - 1);
    return KILN_OK;
}

// ---- KilnGateApi callbacks ----------------------------------------------------------------------

KilnResult KILN_CALL g_bind_foreign(KilnOwner host, KilnStr loader, KilnStr package, KilnOwner* out) {
    if (!g_state || !out || !loader.ptr || !loader.len || !package.ptr || !package.len) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(host)) return KILN_ERR_REVOKED;
    const std::string key = sv(loader) + ":" + sv(package);
    auto it = g_state->foreign_owners.find(key);
    if (it != g_state->foreign_owners.end()) {
        *out = it->second;
        return KILN_OK;
    }
    const KilnOwner o = g_state->next_owner++;
    g_state->owners[o] = key;
    g_state->foreign_owners[key] = o;
    *out = o;
    return KILN_OK;
}

std::string normalize_in_place_ref(const std::string& ref) {
    // Turn "playerState[c:...].foo" or "playerState.foo" into "playerState[*].foo" for schema lookup.
    const size_t lb = ref.find('[');
    const size_t rb = ref.find(']');
    if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
        return ref.substr(0, lb) + "[*]" + ref.substr(rb + 1);
    }
    const size_t dot = ref.find('.');
    if (dot != std::string::npos) return ref.substr(0, dot) + "[*]" + ref.substr(dot);
    return ref;
}

KilnResult KILN_CALL g_declare_in_place(KilnOwner owner, KilnStr ref) {
    if (!g_state || !owner || !ref.ptr || !ref.len) return KILN_ERR_INVALID_ARGUMENT;
    const std::string raw = sv(ref);
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    const std::string norm = normalize_in_place_ref(raw);
    KilnResult rc = KILN_OK;
    if (g_state->valid_in_place.count(norm) == 0) {
        rc = KILN_ERR_NOT_FOUND;
    } else {
        auto& mine = g_state->owner_in_place[owner];
        if (mine.count(norm) == 0 && mine.size() >= KILN_GATE_IN_PLACE_MAX) {
            rc = KILN_ERR_BUFFER_TOO_SMALL;
        } else {
            mine.insert(norm);
        }
    }
    g_state->in_place.push_back({g_state->owner_name_locked(owner), raw, rc});
    return rc;
}

// ---- KilnStartGuardApi callbacks ----------------------------------------------------------------

KilnResult KILN_CALL sg_begin(const KilnStartMod* mod, uint64_t* ticket, uint32_t* skip) {
    if (!g_state || !mod || !ticket || !skip) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    *skip = 0;
    const std::string tag = sv(mod->kind) + ":" + sv(mod->id);
    const uint64_t t = g_state->next_guard++;
    g_state->active_guards[t] = tag;
    g_state->guarded.push_back("begin " + tag);
    *ticket = t;
    return KILN_OK;
}

KilnResult KILN_CALL sg_end(uint64_t ticket) {
    if (!g_state) return KILN_OK;
    std::lock_guard lock(g_state->mu);
    auto it = g_state->active_guards.find(ticket);
    if (it != g_state->active_guards.end()) {
        g_state->guarded.push_back("end " + it->second);
        g_state->active_guards.erase(it);
    }
    return KILN_OK;
}

KilnResult KILN_CALL sg_count(uint32_t* out) {
    if (!out) return KILN_ERR_INVALID_ARGUMENT;
    *out = 0;
    return KILN_OK;
}
KilnResult KILN_CALL sg_get(uint32_t, KilnSkippedMod*) { return KILN_ERR_NOT_FOUND; }
KilnResult KILN_CALL sg_clear(KilnStr, KilnStr) { return KILN_ERR_NOT_FOUND; }
KilnResult KILN_CALL sg_crashing(uint32_t) { return KILN_OK; }

// ---- KilnUiApi callbacks (non-capturing client) -------------------------------------------------

KilnResult KILN_CALL ui_status(KilnUiStatus* out) {
    if (!out || out->size < sizeof(KilnUiStatus)) return KILN_ERR_INVALID_ARGUMENT;
    const uint32_t sz = out->size;
    std::memset(out, 0, sz);
    out->size = sizeof(KilnUiStatus);
    out->wine = 1;
    out->capturing = 0;
    out->menu_open = 0;
    return KILN_OK;
}
bool KILN_CALL ui_mod_keys_blocked() { return false; }

// ---- KilnApi callbacks --------------------------------------------------------------------------

KilnStr KILN_CALL k_version() { return {"1.0.0-rehearsal", 15}; }

void KILN_CALL k_log(KilnOwner owner, int32_t level, KilnStr text) {
    if (!g_state) return;
    std::lock_guard lock(g_state->mu);
    g_state->logs.push_back({g_state->owner_name_locked(owner), level, sv(text)});
}

KilnResult KILN_CALL k_build_info(KilnBuildInfo* out) {
    if (!g_state || !out || out->size < sizeof(KilnBuildInfo)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    std::memset(out, 0, sizeof(KilnBuildInfo));
    out->size = sizeof(KilnBuildInfo);
    out->side = KILN_SIDE_CLIENT;
    std::strncpy(out->exe_sha256, g_state->cfg.table.sha256.c_str(), 64);
    out->verified = g_state->cfg.table.verified ? 1 : 0;
    out->hooks_enabled = 1;
    out->kiln_version = k_version();
    return KILN_OK;
}

bool KILN_CALL k_feature(KilnStr name) {
    if (!g_state || !name.ptr || !name.len) return false;
    std::lock_guard lock(g_state->mu);
    return g_state->feature_on_locked(sv(name));
}

KilnResult KILN_CALL k_path(int32_t kind, char* buffer, size_t capacity, size_t* out_len) {
    if (!g_state || !out_len) return KILN_ERR_INVALID_ARGUMENT;
    const char* sub = nullptr;
    switch (kind) {
        case KILN_PATH_GAME: sub = ""; break;
        case KILN_PATH_KILN: sub = "kiln"; break;
        case KILN_PATH_MODS: sub = "kiln\\mods"; break;
        case KILN_PATH_LOGS: sub = "kiln\\logs"; break;
        case KILN_PATH_DATA: sub = "kiln\\data"; break;
        case KILN_PATH_CONTROL: sub = "kiln\\control"; break;
        case KILN_PATH_CONFIG: sub = "kiln\\config"; break;
        case KILN_PATH_STATE: sub = "kiln\\state"; break;
        default: return KILN_ERR_NOT_FOUND;
    }
    const std::filesystem::path p = *sub ? (g_state->cfg.game_dir / sub) : g_state->cfg.game_dir;
    const std::string s = to_utf8(p.wstring());
    *out_len = s.size();
    if (s.size() > capacity) return KILN_ERR_BUFFER_TOO_SMALL;
    if (buffer && !s.empty()) std::memcpy(buffer, s.data(), s.size());
    return KILN_OK;
}

KilnOwner KILN_CALL k_owner_create(KilnStr id) {
    if (!g_state) return 0;
    std::lock_guard lock(g_state->mu);
    const KilnOwner o = g_state->next_owner++;
    g_state->owners[o] = sv(id);
    return o;
}

void KILN_CALL k_owner_revoke(KilnOwner owner) {
    if (!g_state || !owner) return;
    {
        std::lock_guard lock(g_state->mu);
        if (g_state->revoked.insert(owner).second) {
            g_state->revoked_names.push_back(g_state->owner_name_locked(owner));
        }
        g_state->owner_in_place.erase(owner);
        auto& subs = g_state->tick_subs;
        subs.erase(std::remove_if(subs.begin(), subs.end(), [owner](const TickSub& t) { return t.owner == owner; }),
                   subs.end());
    }
    gf_revoke_owner(owner);
    h_revoke_owner(owner);
}

KilnResult KILN_CALL k_subscribe_tick(KilnOwner owner, int32_t phase, KilnTickFn fn, void* user, KilnHandle* out) {
    if (!g_state || !fn || !out) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    const KilnHandle h = g_state->next_handle++;
    g_state->tick_subs.push_back({h, owner, KILN_WORLD_SERVER, phase, fn, user});
    *out = h;
    return KILN_OK;
}

KilnResult KILN_CALL k_unsubscribe(KilnHandle h) {
    if (!g_state || !h) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    auto& subs = g_state->tick_subs;
    const size_t before = subs.size();
    subs.erase(std::remove_if(subs.begin(), subs.end(), [h](const TickSub& t) { return t.handle == h; }), subs.end());
    return subs.size() != before ? KILN_OK : KILN_ERR_NOT_FOUND;
}

KilnResult KILN_CALL k_post(KilnOwner, KilnTaskFn, void*) { return KILN_ERR_UNAVAILABLE; }
bool KILN_CALL k_on_tick_thread() { return false; }
KilnResult KILN_CALL k_tick_info(KilnTickInfo*) { return KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL k_subscribe_log(KilnOwner, KilnLogLineFn, void*, KilnHandle* out) {
    if (out) *out = g_state ? g_state->next_handle++ : 1;
    return KILN_OK;
}
KilnResult KILN_CALL k_symbol(KilnStr name, uintptr_t* out) { return h_symbol(name, out); }
KilnResult KILN_CALL k_register_service(KilnOwner, KilnStr, const void*) { return KILN_ERR_UNAVAILABLE; }
uintptr_t KILN_CALL k_server_world() { return 0; }
uintptr_t KILN_CALL k_singleton(uintptr_t, KilnStr) { return 0; }
uint32_t KILN_CALL k_side() { return KILN_SIDE_CLIENT; }
uintptr_t KILN_CALL k_world(uint32_t) { return 0; }
bool KILN_CALL k_on_world_thread(uint32_t) { return false; }

KilnResult KILN_CALL k_subscribe_world_tick(KilnOwner owner, uint32_t kind, int32_t phase, KilnTickFn fn, void* user,
                                            KilnHandle* out) {
    if (!g_state || !fn || !out) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lock(g_state->mu);
    if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    const KilnHandle h = g_state->next_handle++;
    g_state->tick_subs.push_back({h, owner, kind, phase, fn, user});
    *out = h;
    return KILN_OK;
}

KilnResult KILN_CALL k_post_world(KilnOwner, uint32_t, KilnTaskFn, void*) { return KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL k_subscribe_world(KilnOwner, KilnWorldEventFn, void*, KilnHandle* out) {
    if (out) *out = g_state ? g_state->next_handle++ : 1;
    return KILN_OK;
}

KilnResult KILN_CALL k_session(KilnSessionInfo* out) {
    if (!out || out->size < sizeof(KilnSessionInfo)) return KILN_ERR_INVALID_ARGUMENT;
    const uint32_t sz = out->size;
    std::memset(out, 0, sz);
    out->size = sizeof(KilnSessionInfo);
    out->state = KILN_SESSION_NONE;
    out->side = KILN_SIDE_CLIENT;
    return KILN_OK;
}

KilnResult KILN_CALL k_run_idle(KilnOwner owner, KilnTaskFn fn, void* user) {
    if (!g_state || !fn) return KILN_ERR_INVALID_ARGUMENT;
    {
        std::lock_guard lock(g_state->mu);
        if (!g_state->owner_alive_locked(owner)) return KILN_ERR_REVOKED;
    }
    fn(user);
    return KILN_OK;
}

KilnResult KILN_CALL k_engine_host(KilnStr engine, KilnEngineHostInfo* out) {
    if (sv(engine) != "greeneye") return KILN_ERR_NOT_FOUND;
    if (out) {
        if (out->size < sizeof(KilnEngineHostInfo)) return KILN_ERR_INVALID_ARGUMENT;
        out->phase = KILN_NATIVE_PHASE_BOOT;
        out->id = {"greeneye-adapter", 16};
        out->name = {"Greeneye Adapter", 16};
    }
    return KILN_OK;
}

const void* KILN_CALL k_service(KilnStr name, uint32_t min_version) {
    static KilnHooksApi hooks{};
    hooks.header = {sizeof hooks, KILN_HOOKS_VERSION};
    hooks.image_base = &h_image_base;
    hooks.image_size = &h_image_size;
    hooks.symbol = &h_symbol;
    hooks.constant = &h_constant;
    hooks.scan = &h_scan;
    hooks.scan_hole = &h_scan_hole;
    hooks.load_symbols = &h_load_symbols;
    hooks.unload_symbols = &h_unload_symbols;
    hooks.read = &h_read;
    hooks.write = &h_write;
    hooks.patch = &h_patch;
    hooks.unpatch = &h_unpatch;
    hooks.revoke = &h_revoke;
    hooks.revoke_owner = &h_revoke_owner;
    hooks.stats = &h_stats;
    hooks.raw_detour = &h_raw_detour;
    hooks.read_original = &h_read_original;
    hooks.code_state = &h_code_state;
    hooks.open_module = &h_open_module;
    hooks.write_owned = &h_write_owned;
    hooks.read_owned = &h_read_owned;
    hooks.note_owned = &h_note_owned;
    hooks.raw_detour_ex = &h_raw_detour_ex;
    hooks.last_refusal = &h_last_refusal;

    static KilnGateFunctionsApi gf{};
    gf.header = {sizeof gf, KILN_GATE_FUNCTIONS_VERSION};
    gf.find = &gf_find;
    gf.find_by_symbol = &gf_find_by_symbol;
    gf.info = &gf_info;
    gf.count = &gf_count;
    gf.at = &gf_at;
    gf.unsubscribe = &gf_unsubscribe;
    gf.revoke_owner = &gf_revoke_owner;
    gf.resolve_address = &gf_resolve_address;
    gf.state = &gf_state;
    gf.address = &gf_address;
    gf.prepare_call = &gf_prepare_call;
    gf.wrap = &gf_wrap;
    gf.wrap_call = &gf_wrap_call;
    gf.find_call = &gf_find_call;
    gf.call_at = &gf_call_at;
    gf.call_link = &gf_call_link;

    static KilnGateApi gate{};
    gate.header = {sizeof gate, KILN_GATE_VERSION};
    gate.bind_foreign = &g_bind_foreign;
    gate.declare_in_place = &g_declare_in_place;

    static KilnStartGuardApi guard{};
    guard.header = {sizeof guard, KILN_START_GUARD_VERSION};
    guard.begin = &sg_begin;
    guard.end = &sg_end;
    guard.count = &sg_count;
    guard.get = &sg_get;
    guard.clear = &sg_clear;
    guard.crashing = &sg_crashing;

    static KilnUiApi ui{};
    ui.header = {sizeof ui, KILN_UI_VERSION};
    ui.status = &ui_status;
    ui.mod_keys_blocked = &ui_mod_keys_blocked;

    // At boot the hidden line service is present, but no player has joined a world.
    static KilnChatApi chat{};
    chat.header = {sizeof chat, KILN_CHAT_VERSION};
    chat.hidden_status = [](KilnChatHiddenStatus* out) -> KilnResult {
        if (!out || out->size < sizeof *out) return KILN_ERR_INVALID_ARGUMENT;
        *out = {};
        out->size = sizeof *out;
        out->client = out->server = KILN_CHAT_HIDDEN_NOT_IN_GAME;
        return KILN_OK;
    };
    chat.hidden_send = [](KilnOwner, KilnStr, KilnStr) -> KilnResult { return KILN_ERR_UNAVAILABLE; };

    const std::string s = sv(name);
    if (s == KILN_CHAT_SERVICE && min_version <= KILN_CHAT_VERSION) return &chat;
    if (s == KILN_HOOKS_SERVICE && min_version <= KILN_HOOKS_VERSION) return &hooks;
    if (s == KILN_GATE_FUNCTIONS_SERVICE && min_version <= KILN_GATE_FUNCTIONS_VERSION) return &gf;
    if (s == KILN_GATE_SERVICE && min_version <= KILN_GATE_VERSION) return &gate;
    if (s == KILN_START_GUARD_SERVICE && min_version <= KILN_START_GUARD_VERSION) return &guard;
    if (s == KILN_UI_SERVICE && min_version <= KILN_UI_VERSION) return &ui;
    return nullptr;
}

KilnApi make_kiln_api() {
    KilnApi a{};
    a.size = sizeof a;
    a.abi_version = KILN_ABI_VERSION;
    a.version = &k_version;
    a.log = &k_log;
    a.build_info = &k_build_info;
    a.feature = &k_feature;
    a.path = &k_path;
    a.owner_create = &k_owner_create;
    a.owner_revoke = &k_owner_revoke;
    a.subscribe_tick = &k_subscribe_tick;
    a.unsubscribe = &k_unsubscribe;
    a.post = &k_post;
    a.on_tick_thread = &k_on_tick_thread;
    a.tick_info = &k_tick_info;
    a.subscribe_log = &k_subscribe_log;
    a.symbol = &k_symbol;
    a.constant = &h_constant;
    a.service = &k_service;
    a.register_service = &k_register_service;
    a.server_world = &k_server_world;
    a.singleton = &k_singleton;
    a.side = &k_side;
    a.world = &k_world;
    a.on_world_thread = &k_on_world_thread;
    a.subscribe_world_tick = &k_subscribe_world_tick;
    a.post_world = &k_post_world;
    a.subscribe_world = &k_subscribe_world;
    a.session = &k_session;
    a.run_idle = &k_run_idle;
    a.engine_host = &k_engine_host;
    return a;
}

}  // namespace

// ---- Public helpers -----------------------------------------------------------------------------

size_t x64_insn_len(const uint8_t* code, size_t max_len) {
    const Insn ix = decode_x64(code, max_len);
    return ix.valid ? ix.len : 0;
}

DecodedPrologue analyze_prologue(const uint8_t* code, size_t avail, size_t need_bytes) {
    DecodedPrologue out{};
    if (!code || avail < need_bytes) {
        out.error = "not enough bytes to decode prologue";
        return out;
    }
    size_t off = 0;
    while (off < need_bytes) {
        const Insn ix = decode_x64(code + off, avail - off);
        if (!ix.valid || !ix.len) {
            out.error = "failed to decode x64 instruction";
            return out;
        }
        if (ix.branch == Insn::Branch::Unsupported) {
            out.error = "unsupported relative branch (loop/jrcxz) in prologue";
            return out;
        }
        if (ix.rip_rel || ix.branch != Insn::Branch::None) out.has_ip_rel = true;
        off += ix.len;
    }
    out.replaced = off;
    out.ok = true;
    return out;
}

size_t build_trampoline(uintptr_t target, const uint8_t* orig, size_t replaced, uint8_t* tramp, size_t tramp_cap) {
    if (!orig || !tramp || !replaced) return 0;
    size_t off = 0, out_pos = 0;
    while (off < replaced) {
        const Insn ix = decode_x64(orig + off, replaced - off);
        if (!ix.valid || !ix.len || ix.branch == Insn::Branch::Unsupported) return 0;
        const uintptr_t src_ip = target + off;
        const uintptr_t dst_ip = reinterpret_cast<uintptr_t>(tramp + out_pos);

        if (ix.rip_rel) {
            if (out_pos + ix.len > tramp_cap) return 0;
            std::memcpy(tramp + out_pos, orig + off, ix.len);
            int32_t old_d = 0;
            std::memcpy(&old_d, orig + off + ix.rip_disp_off, 4);
            const uintptr_t abs_target = src_ip + ix.len + static_cast<intptr_t>(old_d);
            const int64_t new_d = static_cast<int64_t>(abs_target) - static_cast<int64_t>(dst_ip + ix.len);
            if (new_d < INT32_MIN || new_d > INT32_MAX) return 0;
            const int32_t d32 = static_cast<int32_t>(new_d);
            std::memcpy(tramp + out_pos + ix.rip_disp_off, &d32, 4);
            out_pos += ix.len;
        } else if (ix.branch == Insn::Branch::Rel32Call || ix.branch == Insn::Branch::Rel32Jmp) {
            int32_t old_d = 0;
            std::memcpy(&old_d, orig + off + ix.branch_off, 4);
            const uintptr_t abs_target = src_ip + ix.len + static_cast<intptr_t>(old_d);
            const int64_t new_d = static_cast<int64_t>(abs_target) - static_cast<int64_t>(dst_ip + 5);
            if (new_d >= INT32_MIN && new_d <= INT32_MAX) {
                if (out_pos + 5 > tramp_cap) return 0;
                tramp[out_pos] = ix.branch == Insn::Branch::Rel32Call ? 0xE8 : 0xE9;
                const int32_t d32 = static_cast<int32_t>(new_d);
                std::memcpy(tramp + out_pos + 1, &d32, 4);
                out_pos += 5;
            } else if (ix.branch == Insn::Branch::Rel32Jmp) {
                if (out_pos + 14 > tramp_cap) return 0;
                const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
                std::memcpy(tramp + out_pos, j, 6);
                std::memcpy(tramp + out_pos + 6, &abs_target, 8);
                out_pos += 14;
            } else {
                return 0;
            }
        } else if (ix.branch == Insn::Branch::Rel32Jcc) {
            if (out_pos + 6 > tramp_cap) return 0;
            int32_t old_d = 0;
            std::memcpy(&old_d, orig + off + ix.branch_off, 4);
            const uintptr_t abs_target = src_ip + ix.len + static_cast<intptr_t>(old_d);
            const int64_t new_d = static_cast<int64_t>(abs_target) - static_cast<int64_t>(dst_ip + 6);
            if (new_d < INT32_MIN || new_d > INT32_MAX) return 0;
            tramp[out_pos] = 0x0F;
            tramp[out_pos + 1] = static_cast<uint8_t>(0x80u | ix.jcc_cc);
            const int32_t d32 = static_cast<int32_t>(new_d);
            std::memcpy(tramp + out_pos + 2, &d32, 4);
            out_pos += 6;
        } else if (ix.branch == Insn::Branch::Rel8Jmp) {
            const int8_t old_d = static_cast<int8_t>(orig[off + ix.branch_off]);
            const uintptr_t abs_target = src_ip + ix.len + old_d;
            const int64_t new_d = static_cast<int64_t>(abs_target) - static_cast<int64_t>(dst_ip + 5);
            if (new_d >= INT32_MIN && new_d <= INT32_MAX) {
                if (out_pos + 5 > tramp_cap) return 0;
                tramp[out_pos] = 0xE9;
                const int32_t d32 = static_cast<int32_t>(new_d);
                std::memcpy(tramp + out_pos + 1, &d32, 4);
                out_pos += 5;
            } else {
                if (out_pos + 14 > tramp_cap) return 0;
                const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
                std::memcpy(tramp + out_pos, j, 6);
                std::memcpy(tramp + out_pos + 6, &abs_target, 8);
                out_pos += 14;
            }
        } else if (ix.branch == Insn::Branch::Rel8Jcc) {
            if (out_pos + 6 > tramp_cap) return 0;
            const int8_t old_d = static_cast<int8_t>(orig[off + ix.branch_off]);
            const uintptr_t abs_target = src_ip + ix.len + old_d;
            const int64_t new_d = static_cast<int64_t>(abs_target) - static_cast<int64_t>(dst_ip + 6);
            if (new_d < INT32_MIN || new_d > INT32_MAX) return 0;
            tramp[out_pos] = 0x0F;
            tramp[out_pos + 1] = static_cast<uint8_t>(0x80u | ix.jcc_cc);
            const int32_t d32 = static_cast<int32_t>(new_d);
            std::memcpy(tramp + out_pos + 2, &d32, 4);
            out_pos += 6;
        } else {
            if (out_pos + ix.len > tramp_cap) return 0;
            std::memcpy(tramp + out_pos, orig + off, ix.len);
            out_pos += ix.len;
        }
        off += ix.len;
    }

    if (out_pos + 14 > tramp_cap) return 0;
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    const uintptr_t resume = target + replaced;
    std::memcpy(tramp + out_pos, jmp, 6);
    std::memcpy(tramp + out_pos + 6, &resume, 8);
    return out_pos + 14;
}

namespace {

bool pdata_table(uintptr_t image_base, size_t image_size, const RUNTIME_FUNCTION*& rows, size_t& count) {
    rows = nullptr;
    count = 0;
    if (!image_base || image_size < 0x100) return false;
    const auto* base = reinterpret_cast<const uint8_t*>(image_base);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    if (!copy_guarded(&dos, base, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        !copy_guarded(&nt, base + dos.e_lfanew, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE)
        return false;
    const IMAGE_DATA_DIRECTORY& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dir.VirtualAddress || dir.Size < sizeof(RUNTIME_FUNCTION) || dir.VirtualAddress + dir.Size > image_size)
        return false;
    rows = reinterpret_cast<const RUNTIME_FUNCTION*>(base + dir.VirtualAddress);
    count = dir.Size / sizeof(RUNTIME_FUNCTION);
    return true;
}

const RUNTIME_FUNCTION* unwind_root(uintptr_t image_base, size_t image_size, const RUNTIME_FUNCTION* rf, bool* chained) {
    if (chained) *chained = false;
    const RUNTIME_FUNCTION* cur = rf;
    for (int hop = 0; cur && hop < 32; ++hop) {
        if (cur->UnwindData & 1u) {
            if (chained) *chained = true;
            const uint32_t next_rva = cur->UnwindData & ~1u;
            if (next_rva + sizeof(RUNTIME_FUNCTION) > image_size) return cur;
            cur = reinterpret_cast<const RUNTIME_FUNCTION*>(image_base + next_rva);
            continue;
        }
        if (cur->UnwindData + 4 > image_size) return cur;
        uint8_t head[4] = {};
        if (!copy_guarded(head, reinterpret_cast<const void*>(image_base + cur->UnwindData), 4)) return cur;
        if (!((head[0] >> 3) & 0x4u)) return cur;  // not UNW_FLAG_CHAININFO
        if (chained) *chained = true;
        const uint32_t chain_off = cur->UnwindData + 4u + ((static_cast<uint32_t>(head[2]) + 1u) & ~1u) * 2u;
        if (chain_off + sizeof(RUNTIME_FUNCTION) > image_size) return cur;
        cur = reinterpret_cast<const RUNTIME_FUNCTION*>(image_base + chain_off);
    }
    return cur;
}

}  // namespace

EntryKind pdata_entry_of(uintptr_t image_base, size_t image_size, const uint8_t* orig_text, uintptr_t text_base,
                         size_t text_size, uintptr_t addr, uintptr_t* func_start) {
    if (func_start) *func_start = 0;
    if (addr < image_base || addr >= image_base + image_size) return EntryKind::Between;
    const uint32_t rva = static_cast<uint32_t>(addr - image_base);
    const RUNTIME_FUNCTION* rows = nullptr;
    size_t count = 0;
    if (!pdata_table(image_base, image_size, rows, count)) return EntryKind::Between;

    // Binary search for the last entry with BeginAddress <= rva.
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rows[mid].BeginAddress <= rva) lo = mid + 1;
        else hi = mid;
    }
    const RUNTIME_FUNCTION* prev = lo > 0 ? &rows[lo - 1] : nullptr;
    if (prev && rva >= prev->BeginAddress && rva < prev->EndAddress) {
        bool is_chained = false;
        const RUNTIME_FUNCTION* root = unwind_root(image_base, image_size, prev, &is_chained);
        if (func_start && root) *func_start = image_base + root->BeginAddress;
        if (is_chained) return EntryKind::Part;
        return rva == prev->BeginAddress ? EntryKind::Start : EntryKind::Inside;
    }

    // Not in any .pdata entry: check if it looks like a leaf function on a 16-byte boundary.
    if (orig_text && addr >= text_base && addr < text_base + text_size && (rva & 15u) == 0) {
        const size_t off = static_cast<size_t>(addr - text_base);
        const bool after_prev_end = prev && prev->EndAddress == rva;
        const bool after_pad = off > 0 && (orig_text[off - 1] == 0xCC || orig_text[off - 1] == 0xC3 || orig_text[off - 1] == 0x90);
        if (off == 0 || after_prev_end || after_pad) {
            if (func_start) *func_start = addr;
            return EntryKind::Leaf;
        }
    }
    return EntryKind::Between;
}

bool pdata_same_function(uintptr_t image_base, size_t image_size, const uint8_t* orig_text, uintptr_t text_base,
                         size_t text_size, uintptr_t func_addr, uintptr_t site_addr) {
    if (site_addr == func_addr) return true;
    uintptr_t root_f = 0, root_s = 0;
    const EntryKind fk = pdata_entry_of(image_base, image_size, orig_text, text_base, text_size, func_addr, &root_f);
    const EntryKind sk = pdata_entry_of(image_base, image_size, orig_text, text_base, text_size, site_addr, &root_s);
    const bool f_in = (fk == EntryKind::Start || fk == EntryKind::Inside || fk == EntryKind::Part);
    const bool s_in = (sk == EntryKind::Start || sk == EntryKind::Inside || sk == EntryKind::Part);
    // Matches Kiln's sigdb::same_function_in: both addresses resolve to the same primary .pdata function entry
    // (including interior anchors like render.outlinePalette0 / Palette1 whose symbol sits mid-function).
    if (f_in && s_in) return root_f != 0 && root_f == root_s;
    // Leaf function fallback: site_addr lies in the gap starting at func_addr before the next .pdata entry.
    if (fk != EntryKind::Leaf || site_addr < func_addr) return false;
    const RUNTIME_FUNCTION* rows = nullptr;
    size_t count = 0;
    if (!pdata_table(image_base, image_size, rows, count)) return false;
    const uint32_t frva = static_cast<uint32_t>(func_addr - image_base);
    const uint32_t srva = static_cast<uint32_t>(site_addr - image_base);
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rows[mid].BeginAddress <= frva) lo = mid + 1;
        else hi = mid;
    }
    const uint32_t gap_end = lo < count ? rows[lo].BeginAddress : static_cast<uint32_t>(text_base + text_size - image_base);
    return srva < gap_end;
}

bool load_table_json(const nlohmann::json& doc, Table& out, std::string& error) {
    out = Table{};
    if (!doc.is_object()) return error = "table JSON is not an object", false;
    out.sha256 = doc.value("sha256", std::string());
    out.side = doc.value("side", std::string("client"));
    out.steam_build = doc.value("steam_build", uint64_t{0});
    out.verified = doc.value("verified", false);

    if (doc.contains("symbols") && doc["symbols"].is_object()) {
        for (auto it = doc["symbols"].begin(); it != doc["symbols"].end(); ++it) {
            if (it.value().is_number_unsigned() || it.value().is_number_integer())
                out.symbols.push_back({it.key(), it.value().get<uint32_t>()});
        }
    }
    if (doc.contains("constants") && doc["constants"].is_object()) {
        for (const auto& [key, value] : doc["constants"].items())
            out.constants.emplace_back(key, value.get<int64_t>());
    }
    if (doc.contains("features") && doc["features"].is_object()) {
        for (auto it = doc["features"].begin(); it != doc["features"].end(); ++it) {
            if (it.value().is_boolean()) out.features.push_back({it.key(), it.value().get<bool>()});
        }
    }
    if (doc.contains("functions") && doc["functions"].is_array()) {
        for (const auto& f : doc["functions"]) {
            TableFunc tf{};
            tf.id = f.value("id", std::string());
            tf.stable_id = f.value("stable_id", uint32_t{0});
            tf.symbol = f.value("symbol", std::string());
            tf.display_name = f.value("display_name", tf.id);
            tf.side = f.value("side", uint32_t{KILN_GF_SIDE_BOTH});
            tf.thread = f.value("thread", uint32_t{KILN_GF_THREAD_ANY});
            tf.stability = f.value("stability", uint32_t{KILN_GF_STABILITY_INTERNAL});
            tf.modes = f.value("modes", uint32_t{0});
            tf.capability = f.value("capability", std::string());
            tf.rva = f.value("rva", uint32_t{0});
            tf.state = f.value("state", uint32_t{KILN_GF_STATE_UNRESOLVED});
            out.functions.push_back(std::move(tf));
        }
    }
    if (doc.contains("calls") && doc["calls"].is_array()) {
        for (const auto& c : doc["calls"]) {
            TableCall tc{};
            tc.name = c.value("name", std::string());
            tc.display_name = c.value("display_name", tc.name);
            tc.func_id = c.value("func_id", uint32_t{0});
            tc.func = c.value("func", std::string());
            tc.call_index = c.value("call_index", uint32_t{0});
            tc.callee = c.value("callee", std::string());
            tc.callee_id = c.value("callee_id", uint32_t{0});
            tc.symbol = c.value("symbol", std::string());
            tc.side = c.value("side", uint32_t{KILN_GF_SIDE_BOTH});
            tc.capability = c.value("capability", std::string());
            tc.rva = c.value("rva", uint32_t{0});
            out.calls.push_back(std::move(tc));
        }
    }
    if (doc.contains("inPlaceFields") && doc["inPlaceFields"].is_array()) {
        for (const auto& s : doc["inPlaceFields"])
            if (s.is_string()) out.in_place_fields.push_back(s.get<std::string>());
    }
    return true;
}

// ---- StandInKiln class --------------------------------------------------------------------------

static KilnApi g_api = make_kiln_api();

StandInKiln::StandInKiln() = default;
StandInKiln::~StandInKiln() { reset(); }

void StandInKiln::init(const KilnConfig& cfg) {
    reset();
    auto* st = new State();
    st->cfg = cfg;
    st->ready = true;
    st->owners[1] = "native:greeneye-adapter";
    for (const auto& sym : cfg.table.symbols) {
        const uintptr_t addr = sym.rva ? (cfg.image_base + sym.rva) : 0;
        st->sym_by_name[sym.name] = addr;
        if (addr) st->sym_by_addr.try_emplace(addr, sym.name);
    }
    for (const auto& [k, v] : cfg.table.features) st->features[k] = v;
    for (size_t i = 0; i < cfg.table.functions.size(); ++i) {
        const TableFunc& f = cfg.table.functions[i];
        st->func_by_id[f.stable_id] = i;
        st->func_by_name[f.id] = i;
        if (!f.symbol.empty()) st->func_by_sym.try_emplace(f.symbol, i);
        if (f.rva) st->func_by_addr.try_emplace(cfg.image_base + f.rva, i);
    }
    for (size_t i = 0; i < cfg.table.calls.size(); ++i) {
        st->call_by_name[cfg.table.calls[i].name] = i;
    }
    for (const std::string& field : cfg.table.in_place_fields) {
        st->valid_in_place.insert(normalize_in_place_ref(field));
    }
    g_state = st;
}

void StandInKiln::reset() {
    if (g_state) {
        delete g_state;
        g_state = nullptr;
    }
}

const KilnApi* StandInKiln::api() const { return g_state ? &g_api : nullptr; }
KilnOwner StandInKiln::adapter_owner() const { return g_state ? KilnOwner{1} : KilnOwner{0}; }

void StandInKiln::fire_client_pre_tick() {
    if (!g_state) return;
    std::vector<TickSub> subs;
    {
        std::lock_guard lock(g_state->mu);
        for (const TickSub& t : g_state->tick_subs)
            if (t.world_kind == KILN_WORLD_CLIENT && t.phase == KILN_TICK_PRE) subs.push_back(t);
    }
    KilnTickInfo info{};
    info.size = sizeof info;
    info.world_kind = KILN_WORLD_CLIENT;
    info.step = 1;
    client_tick = true;
    for (const TickSub& t : subs) {
        if (t.fn) t.fn(&info, t.user);
    }
    client_tick = false;
}

std::vector<CodeRecord> StandInKiln::code_records() const {
    std::vector<CodeRecord> out;
    if (!g_state) return out;
    std::lock_guard lock(g_state->mu);
    for (const auto& [addr, ts] : g_state->targets) {
        if (!ts->active_patch) continue;
        std::string label;
        KilnOwner owner = 0;
        for (const auto& l : ts->links) {
            if (l->live) {
                label = l->label;
                owner = l->owner;
                break;
            }
        }
        out.push_back({addr, ts->replaced, ts->brought ? "brought" : "detour", label, owner, ts->foreign_before});
    }
    for (const auto& [site, cs] : g_state->calls) {
        if (!cs->patched) continue;
        std::string label;
        KilnOwner owner = 0;
        for (const auto& l : cs->links) {
            if (l->live) {
                label = l->label;
                owner = l->owner;
                break;
            }
        }
        out.push_back({site, 5, "call", label, owner, false});
    }
    for (const auto& [_, pe] : g_state->patches) {
        if (!pe.active) continue;
        out.push_back({pe.address, pe.orig_bytes.size(), "patch", "", pe.owner, false});
    }
    return out;
}

std::vector<AdapterPlace> StandInKiln::adapter_places() const {
    std::vector<AdapterPlace> out;
    if (!g_state) return out;
    std::lock_guard lock(g_state->mu);
    const KilnOwner self = 1;
    // Map raw hook handles that came through gf_wrap so we report kind "wrap" vs "detour".
    std::set<KilnHandle> wrapped_hooks;
    for (const auto& [_, hook_h] : g_state->gf_to_hook) wrapped_hooks.insert(hook_h);

    for (const auto& [addr, ts] : g_state->targets) {
        if (!ts->active_patch) continue;
        uint32_t count = 0;
        bool any_wrap = false;
        std::string label;
        for (const auto& l : ts->links) {
            if (!l->live || l->owner != self) continue;
            ++count;
            if (wrapped_hooks.count(l->handle)) any_wrap = true;
            if (label.empty()) label = l->label;
        }
        if (!count) continue;
        std::string func;
        if (auto fit = g_state->func_by_addr.find(addr); fit != g_state->func_by_addr.end())
            func = g_state->cfg.table.functions[fit->second].id;
        out.push_back({func, any_wrap ? "wrap" : "detour", label, addr, ts->replaced, count});
    }
    for (const auto& [site, cs] : g_state->calls) {
        if (!cs->patched) continue;
        uint32_t count = 0;
        std::string label;
        for (const auto& l : cs->links) {
            if (!l->live || l->owner != self) continue;
            ++count;
            if (label.empty()) label = l->label;
        }
        if (!count) continue;
        const std::string cname = g_state->cfg.table.calls[cs->table_index].name;
        out.push_back({cname, "call", label, site, 5, count});
    }
    return out;
}

std::vector<NoteRecord> StandInKiln::note_records() const {
    if (!g_state) return {};
    std::lock_guard lock(g_state->mu);
    return g_state->notes;
}

std::vector<InPlaceRecord> StandInKiln::in_place_records() const {
    if (!g_state) return {};
    std::lock_guard lock(g_state->mu);
    return g_state->in_place;
}

std::vector<LogLine> StandInKiln::logs() const {
    if (!g_state) return {};
    std::lock_guard lock(g_state->mu);
    return g_state->logs;
}

std::vector<std::string> StandInKiln::opened_modules() const {
    std::vector<std::string> out;
    if (!g_state) return out;
    std::lock_guard lock(g_state->mu);
    for (const OpenedModule& m : g_state->opened_modules) out.push_back(m.name);
    return out;
}

std::vector<std::string> StandInKiln::guarded_events() const {
    if (!g_state) return {};
    std::lock_guard lock(g_state->mu);
    return g_state->guarded;
}

std::vector<std::string> StandInKiln::revoked_owners() const {
    if (!g_state) return {};
    std::lock_guard lock(g_state->mu);
    return g_state->revoked_names;
}

}  // namespace rehearsal
