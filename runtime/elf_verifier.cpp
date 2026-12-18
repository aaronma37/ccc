#include "elf_verifier.hpp"

#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fstream>
#include <set>
#include <vector>

namespace ccc {

namespace {

const std::set<std::string> kAllowedCrtExports = {
    "plugin_describe",
    "_init",
    "_fini",
    "__bss_start",
    "_edata",
    "_end",
    "__gmon_start__",
};

const std::set<std::string> kAllowedStaticNeeded = {
    "libc.so.6",
    "libm.so.6",
    "libgcc_s.so.1",
    "ld-linux-x86-64.so.2",
};

const std::set<std::string> kAllowedHeapNeeded = {
    "libc.so.6",
    "libm.so.6",
    "libgcc_s.so.1",
    "ld-linux-x86-64.so.2",
    "libstdc++.so.6",
};

const std::set<std::string> kAllowedGpuDisplayNeeded = {
    "libGL.so.1",
    "libOpenGL.so.0",
    "libGLX.so.0",
    "libEGL.so.1",
    "libX11.so.6",
    "libSDL2-2.0.so.0",
    "libvulkan.so.1",
};

const std::set<std::string> kAlwaysBannedUnd = {
    "dlopen", "dlsym", "dlmopen", "dlclose", "pthread_create",
};

const std::set<std::string> kHeapUnd = {
    "malloc", "calloc", "realloc", "free", "posix_memalign", "aligned_alloc",
    "_Znwm", "_Znam", "_ZdlPv", "_ZdaPv", "_ZdlPvm", "_ZdaPvm",
    "_ZnwmSt11align_val_t", "_ZnamSt11align_val_t",
};

const std::set<std::string> kNonDetUnd = {
    "clock_gettime", "gettimeofday", "time", "timespec_get",
    "rand", "srand", "random", "srandom", "drand48", "lrand48", "getrandom",
};

const std::set<std::string> kNetUnd = {
    "socket", "connect", "bind", "listen", "accept", "accept4",
    "sendto", "recvfrom", "getaddrinfo",
};

const std::set<std::string> kFsUnd = {
    "open", "open64", "openat", "fopen", "fopen64", "creat",
    "shm_open", "unlink", "rename", "mkdir",
};

const std::set<std::string> kDeviceIoUnd = {
    "ioctl",
};

const std::set<std::string> kAllowedLeafUnd = {
    // Minimal C runtime & compiler intrinsics
    "memcpy", "memmove", "memset", "memcmp", "strlen",
    "__stack_chk_fail", "_GLOBAL_OFFSET_TABLE_",
    // Minimal libm math functions
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2",
    "sinf", "cosf", "tanf", "asinf", "acosf", "atanf", "atan2f",
    "sqrt", "sqrtf", "fabs", "fabsf", "floor", "floorf", "ceil", "ceilf",
    "pow", "powf", "exp", "expf", "log", "logf", "fmod", "fmodf", "hypot", "hypotf",
};

std::string strip_sym_version(const std::string& sym) {
    auto pos = sym.find('@');
    return (pos == std::string::npos) ? sym : sym.substr(0, pos);
}

bool is_zero_hash(const uint8_t h[32]) {
    for (int i = 0; i < 32; ++i) {
        if (h[i] != 0) return false;
    }
    return true;
}

} // namespace

ElfVerifyResult verify_plugin_elf(const std::string& so_path, size_t max_code_rodata_bytes) {
    ElfVerifyResult res;

    std::ifstream ifs(so_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        res.errors.push_back("Cannot open plugin binary: " + so_path);
        return res;
    }
    const auto file_size = static_cast<size_t>(ifs.tellg());
    if (file_size < sizeof(Elf64_Ehdr)) {
        res.errors.push_back("File too small to be an ELF64 binary: " + so_path);
        return res;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(file_size);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(file_size))) {
        res.errors.push_back("Failed to read plugin binary: " + so_path);
        return res;
    }
    return verify_plugin_elf_bytes(buf.data(), buf.size(), so_path, max_code_rodata_bytes);
}

ElfVerifyResult verify_plugin_elf_bytes(const uint8_t* data,
                                        size_t file_size,
                                        const std::string& so_path,
                                        size_t max_code_rodata_bytes) {
    ElfVerifyResult res;
    if (!data || file_size < sizeof(Elf64_Ehdr)) {
        res.errors.push_back("File too small to be an ELF64 binary: " + so_path);
        return res;
    }
    const uint8_t* buf_data = data;

    Elf64_Ehdr ehdr_val{};
    std::memcpy(&ehdr_val, buf_data, sizeof(Elf64_Ehdr));
    const Elf64_Ehdr* ehdr = &ehdr_val;
    if (std::memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
        ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr->e_type != ET_DYN) {
        res.errors.push_back("Not a valid ELF64 shared object (ET_DYN): " + so_path);
        return res;
    }

    if (ehdr->e_shoff == 0 || ehdr->e_shnum == 0 ||
        ehdr->e_shentsize != sizeof(Elf64_Shdr) ||
        ehdr->e_shoff > file_size ||
        static_cast<size_t>(ehdr->e_shnum) * sizeof(Elf64_Shdr) > file_size - ehdr->e_shoff) {
        res.errors.push_back("Invalid ELF section header table in: " + so_path);
        return res;
    }

    std::vector<Elf64_Shdr> shdrs_vec(ehdr->e_shnum);
    std::memcpy(shdrs_vec.data(), buf_data + ehdr->e_shoff,
                static_cast<size_t>(ehdr->e_shnum) * sizeof(Elf64_Shdr));
    const Elf64_Shdr* shdrs = shdrs_vec.data();
    const uint8_t* buf = buf_data;
    if (ehdr->e_shstrndx >= ehdr->e_shnum) {
        res.errors.push_back("Invalid ELF section string table index in: " + so_path);
        return res;
    }
    auto range_ok = [&](uint64_t off, uint64_t sz) -> bool {
        return off <= file_size && sz <= (file_size - off);
    };
    auto safe_cstr = [](const char* base, size_t max_len, uint64_t off) -> std::string {
        if (off >= max_len) return "";
        const char* p = base + off;
        size_t rem = max_len - static_cast<size_t>(off);
        const void* nul = std::memchr(p, '\0', rem);
        size_t len = nul ? static_cast<size_t>(static_cast<const char*>(nul) - p) : rem;
        return std::string(p, len);
    };

    const auto& shstr_sh = shdrs[ehdr->e_shstrndx];
    if (!range_ok(shstr_sh.sh_offset, shstr_sh.sh_size)) {
        res.errors.push_back("Truncated .shstrtab in: " + so_path);
        return res;
    }
    const char* shstrtab = reinterpret_cast<const char*>(buf + shstr_sh.sh_offset);

    const Elf64_Shdr* dynsym_sh = nullptr;
    const Elf64_Shdr* dynamic_sh = nullptr;
    const Elf64_Shdr* meta_sh = nullptr;
    size_t code_rodata = 0;

    for (uint16_t i = 0; i < ehdr->e_shnum; ++i) {
        const auto& sh = shdrs[i];
        if (!range_ok(sh.sh_offset, sh.sh_size) && sh.sh_type != SHT_NOBITS) continue;
        std::string name = safe_cstr(shstrtab, static_cast<size_t>(shstr_sh.sh_size), sh.sh_name);
        if (sh.sh_type == SHT_DYNSYM) dynsym_sh = &sh;
        if (sh.sh_type == SHT_DYNAMIC) dynamic_sh = &sh;
        if (name == CCC_META_SECTION) meta_sh = &sh;
        if ((sh.sh_flags & SHF_ALLOC) != 0 && (sh.sh_flags & SHF_WRITE) == 0 &&
            sh.sh_type != SHT_NOBITS) {
            code_rodata += static_cast<size_t>(sh.sh_size);
        }
    }
    res.code_rodata_bytes = code_rodata;

    // 1. Verify .ccc_meta section (magic, ABI version, CoreApi SHA-256)
    if (!meta_sh || meta_sh->sh_size < sizeof(CccPluginElfMeta) ||
        !range_ok(meta_sh->sh_offset, sizeof(CccPluginElfMeta))) {
        res.errors.push_back("Missing or invalid '" CCC_META_SECTION
                             "' section (did you include CCC_ELF_META(...)?).");
        return res;
    }
    std::memcpy(&res.meta, buf + meta_sh->sh_offset, sizeof(CccPluginElfMeta));
    if (res.meta.magic != CCC_META_MAGIC) {
        res.errors.push_back("Invalid .ccc_meta magic.");
        return res;
    }
    if (res.meta.abi_version != CCC_ABI_VERSION) {
        res.errors.push_back("Host ABI version mismatch in .ccc_meta (got " +
                             std::to_string(res.meta.abi_version) + ", expected " +
                             std::to_string(CCC_ABI_VERSION) + ").");
        return res;
    }
    static constexpr uint8_t kHostCoreApiSha256[32] = CCC_CORE_API_SHA256_INIT;
    if (!is_zero_hash(kHostCoreApiSha256) &&
        std::memcmp(res.meta.core_api_sha256, kHostCoreApiSha256, 32) != 0) {
        res.errors.push_back("Host CoreApi SHA-256 mismatch in .ccc_meta "
                             "(plugin was compiled against a different core_api.h).");
        return res;
    }

    // 2. Enforce .text + .rodata binary size ceiling unless CAP_LARGE_BINARY is declared
    if (max_code_rodata_bytes > 0 && code_rodata > max_code_rodata_bytes &&
        (res.meta.capabilities & CCC_CAP_LARGE_BINARY) == 0) {
        res.errors.push_back("Binary size cap violation: .text+.rodata is " +
                             std::to_string(code_rodata) + " bytes (limit " +
                             std::to_string(max_code_rodata_bytes) +
                             " bytes). Isolate heavy libs into a CAP_LARGE_BINARY service plugin.");
    }

    // 3. Verify DT_NEEDED allowlist
    if (dynamic_sh && dynamic_sh->sh_link < ehdr->e_shnum &&
        range_ok(dynamic_sh->sh_offset, dynamic_sh->sh_size)) {
        const auto& dynstr_sh = shdrs[dynamic_sh->sh_link];
        if (range_ok(dynstr_sh.sh_offset, dynstr_sh.sh_size)) {
            const char* dynstr = reinterpret_cast<const char*>(buf + dynstr_sh.sh_offset);
            const size_t count = static_cast<size_t>(dynamic_sh->sh_size / sizeof(Elf64_Dyn));
            const auto& allowed = (res.meta.memory_tier == CCC_MEM_STATIC_ONLY)
                                      ? kAllowedStaticNeeded
                                      : kAllowedHeapNeeded;
            for (size_t i = 0; i < count; ++i) {
                Elf64_Dyn dyn{};
                std::memcpy(&dyn, buf + dynamic_sh->sh_offset + i * sizeof(Elf64_Dyn), sizeof(Elf64_Dyn));
                if (dyn.d_tag == DT_NEEDED) {
                    std::string lib = safe_cstr(dynstr, static_cast<size_t>(dynstr_sh.sh_size), dyn.d_un.d_val);
                    res.needed_libs.push_back(lib);
                    const bool gpu_allowed = ((res.meta.capabilities & CCC_CAP_VULKAN_COMPUTE) != 0) &&
                                             kAllowedGpuDisplayNeeded.count(lib);
                    if (!allowed.count(lib) && !gpu_allowed) {
                        res.errors.push_back("Forbidden dynamic library dependency (DT_NEEDED): '" + lib +
                                             "'. Layer 3 plugins must statically link dependencies with -fPIC.");
                    }
                }
            }
        }
    }

    // 4. Verify .dynsym exports & UND imports
    if (!dynsym_sh || dynsym_sh->sh_link >= ehdr->e_shnum ||
        !range_ok(dynsym_sh->sh_offset, dynsym_sh->sh_size)) {
        res.errors.push_back("Missing .dynsym table.");
        return res;
    }
    const auto& symstr_sh = shdrs[dynsym_sh->sh_link];
    if (!range_ok(symstr_sh.sh_offset, symstr_sh.sh_size)) {
        res.errors.push_back("Truncated .dynstr table.");
        return res;
    }
    const char* symstr = reinterpret_cast<const char*>(buf + symstr_sh.sh_offset);
    const size_t sym_count = static_cast<size_t>(dynsym_sh->sh_size / sizeof(Elf64_Sym));

    bool found_describe = false;
    for (size_t i = 1; i < sym_count; ++i) {
        Elf64_Sym s{};
        std::memcpy(&s, buf + dynsym_sh->sh_offset + i * sizeof(Elf64_Sym), sizeof(Elf64_Sym));
        if (s.st_name >= symstr_sh.sh_size) continue;
        std::string name = strip_sym_version(
            safe_cstr(symstr, static_cast<size_t>(symstr_sh.sh_size), s.st_name));
        if (name.empty()) continue;

        const unsigned bind = ELF64_ST_BIND(s.st_info);
        const unsigned vis = ELF64_ST_VISIBILITY(s.st_other);

        if (s.st_shndx != SHN_UNDEF) {
            if ((bind == STB_GLOBAL || bind == STB_WEAK) && vis == STV_DEFAULT) {
                res.exported_symbols.push_back(name);
                if (name == "plugin_describe") {
                    found_describe = true;
                } else if (!kAllowedCrtExports.count(name)) {
                    res.errors.push_back("Leaked exported symbol in .dynsym: '" + name +
                                         "'. Only 'plugin_describe' may be exported.");
                }
            }
        } else {
            if (kAlwaysBannedUnd.count(name)) {
                res.errors.push_back("Forbidden imported symbol (UND): '" + name +
                                     "' (dynamic loading / raw thread creation is banned in Layer 3).");
            }
            if (res.meta.memory_tier == CCC_MEM_STATIC_ONLY && kHeapUnd.count(name)) {
                res.errors.push_back("Heap compliance violation: plugin declared MEM_STATIC_ONLY "
                                     "but imports heap symbol '" + name + "'.");
            }
            if (res.meta.determinism_tier == CCC_DET_DETERMINISTIC && kNonDetUnd.count(name)) {
                res.errors.push_back("Determinism violation: plugin declared DET_DETERMINISTIC "
                                     "but imports non-deterministic OS symbol '" + name +
                                     "'. Use CoreApi->now_ns() / CoreApi->rand_u64() or opt into DET_NON_DETERMINISTIC.");
            }
            if ((res.meta.capabilities & CCC_CAP_NETWORK) == 0 && kNetUnd.count(name)) {
                res.errors.push_back("Capability violation: plugin imports network symbol '" + name +
                                     "' without declaring CCC_CAP_NETWORK.");
            }
            if ((res.meta.capabilities & CCC_CAP_FILESYSTEM) == 0 && kFsUnd.count(name)) {
                res.errors.push_back("Capability violation: plugin imports filesystem symbol '" + name +
                                     "' without declaring CCC_CAP_FILESYSTEM.");
            }
            if ((res.meta.capabilities & CCC_CAP_DEVICE_IO) == 0 && kDeviceIoUnd.count(name)) {
                res.errors.push_back("Capability violation: plugin imports device I/O symbol '" + name +
                                     "' without declaring CCC_CAP_DEVICE_IO.");
            }
        }
    }

    if (!found_describe) {
        res.errors.push_back("Plugin does not export required C-ABI entry point 'plugin_describe'.");
    }

    res.ok = res.errors.empty();
    return res;
}

ElfVerifyResult verify_leaf_archive(const std::string& archive_path, size_t max_code_rodata_bytes) {
    ElfVerifyResult res;

    std::ifstream ifs(archive_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        res.errors.push_back("Cannot open Leaf Library archive: " + archive_path);
        return res;
    }
    const auto file_size = static_cast<size_t>(ifs.tellg());
    if (file_size < 8) {
        res.errors.push_back("File too small to be a Unix .a archive: " + archive_path);
        return res;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(file_size);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(file_size))) {
        res.errors.push_back("Failed to read Leaf Library archive: " + archive_path);
        return res;
    }

    if (std::memcmp(buf.data(), "!<arch>\n", 8) != 0) {
        res.errors.push_back("Invalid .a archive header in: " + archive_path);
        return res;
    }

    std::set<std::string> defined_syms;
    std::set<std::string> undef_syms;
    size_t total_code_rodata = 0;
    size_t obj_count = 0;

    size_t pos = 8;
    while (pos + 60 <= file_size) {
        const char* hdr = reinterpret_cast<const char*>(buf.data() + pos);
        if (hdr[58] != '`' || hdr[59] != '\n') {
            res.errors.push_back("Corrupt ar member header in: " + archive_path);
            return res;
        }
        std::string mname(hdr, 16);
        std::string msize_str(hdr + 48, 10);
        size_t msize = static_cast<size_t>(std::strtoull(msize_str.c_str(), nullptr, 10));
        size_t mdata_off = pos + 60;
        if (mdata_off + msize > file_size) {
            res.errors.push_back("Truncated ar member in: " + archive_path);
            return res;
        }

        // Skip symbol index ("/" or "//" or "/SYM64/")
        bool is_special = (!mname.empty() && mname[0] == '/');
        if (!is_special && msize >= sizeof(Elf64_Ehdr) &&
            std::memcmp(buf.data() + mdata_off, ELFMAG, SELFMAG) == 0) {
            const uint8_t* obj = buf.data() + mdata_off;
            const auto* ehdr = reinterpret_cast<const Elf64_Ehdr*>(obj);
            if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_type != ET_REL) {
                res.errors.push_back("Leaf archive member is not an ELF64 ET_REL object.");
                return res;
            }
            ++obj_count;

            if (ehdr->e_shoff + static_cast<size_t>(ehdr->e_shnum) * ehdr->e_shentsize <= msize) {
                const auto* shdrs = reinterpret_cast<const Elf64_Shdr*>(obj + ehdr->e_shoff);
                for (uint16_t i = 0; i < ehdr->e_shnum; ++i) {
                    const auto& sh = shdrs[i];
                    if ((sh.sh_flags & SHF_ALLOC) != 0 && (sh.sh_flags & SHF_WRITE) == 0 &&
                        sh.sh_type != SHT_NOBITS) {
                        total_code_rodata += static_cast<size_t>(sh.sh_size);
                    }
                    if (sh.sh_type == SHT_SYMTAB && sh.sh_link < ehdr->e_shnum) {
                        const auto& str_sh = shdrs[sh.sh_link];
                        if (str_sh.sh_offset + str_sh.sh_size > msize) continue;
                        const char* strtab = reinterpret_cast<const char*>(obj + str_sh.sh_offset);
                        const auto* syms = reinterpret_cast<const Elf64_Sym*>(obj + sh.sh_offset);
                        size_t scount = sh.sh_size / sizeof(Elf64_Sym);
                        for (size_t s = 1; s < scount; ++s) {
                            if (syms[s].st_name >= str_sh.sh_size) continue;
                            std::string sname = strip_sym_version(strtab + syms[s].st_name);
                            if (sname.empty()) continue;
                            if (syms[s].st_shndx == SHN_UNDEF) {
                                undef_syms.insert(sname);
                            } else {
                                defined_syms.insert(sname);
                            }
                        }
                    }
                }
            }
        }

        pos = mdata_off + msize;
        if (pos % 2 == 1) ++pos; // ar members are 2-byte aligned
    }

    if (obj_count == 0) {
        res.errors.push_back("Leaf archive contains no ELF64 object files: " + archive_path);
    }

    res.code_rodata_bytes = total_code_rodata;
    if (max_code_rodata_bytes > 0 && total_code_rodata > max_code_rodata_bytes) {
        res.errors.push_back("Leaf Library size cap violation: .text+.rodata is " +
                             std::to_string(total_code_rodata) + " bytes (limit " +
                             std::to_string(max_code_rodata_bytes) + " bytes).");
    }

    for (const auto& sym : undef_syms) {
        if (defined_syms.count(sym)) continue;
        if (kAllowedLeafUnd.count(sym)) continue;
        res.errors.push_back("Leaf Library forbidden external symbol (UND): '" + sym +
                             "'. Leaf libraries must be zero-dependency, heap-free utilities.");
    }

    res.ok = res.errors.empty();
    return res;
}

} // namespace ccc
