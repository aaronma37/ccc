#include "sha256.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ccc::idl {

enum class TokKind {
    Ident, Number,
    LBrace, RBrace, LParen, RParen, LBracket, RBracket,
    Colon, Semi, Comma, Arrow, Star, At,
    Eof
};

struct Token {
    TokKind kind;
    std::string text;
    int line;
};

struct TypeRef {
    std::string base;
    bool is_slice = false;
    bool is_const = false;
    bool is_mut_ref = false;
    bool is_array = false;
    size_t array_len = 0;
};

struct Field {
    std::string name;
    TypeRef type;
};

struct DataStruct {
    std::string name;
    std::vector<Field> fields;
};

struct Method {
    std::string name;
    std::vector<Field> params;
    std::string ret_type; // "void" or primitive/handle
};

struct InterfaceDecl {
    std::string name;
    std::vector<Method> methods;
};

struct ContractAst {
    std::string name;
    std::string version = "v1";
    bool explicit_version = false;
    std::vector<std::string> opaques;
    std::vector<DataStruct> structs;
    std::vector<InterfaceDecl> interfaces;
};

static const std::set<std::string> kPrimitives = {
    "i8", "i16", "i32", "i64",
    "u8", "u16", "u32", "u64",
    "f32", "f64", "bool",
    // Layer 1.5 frozen built-in POD primitives
    "TimestampNs", "Vec3f", "Quatf"
};

static bool is_layer15_primitive(const std::string& t) {
    return t == "TimestampNs" || t == "Vec3f" || t == "Quatf";
}

static std::string to_c_type(const std::string& t, const std::string& ver_suffix) {
    if (t == "i8") return "int8_t";
    if (t == "i16") return "int16_t";
    if (t == "i32") return "int32_t";
    if (t == "i64") return "int64_t";
    if (t == "u8") return "uint8_t";
    if (t == "u16") return "uint16_t";
    if (t == "u32") return "uint32_t";
    if (t == "u64") return "uint64_t";
    if (t == "f32") return "float";
    if (t == "f64") return "double";
    if (t == "bool") return "bool";
    if (t == "void") return "void";
    if (t == "TimestampNs") return "CccTimestampNs";
    if (t == "Vec3f") return "CccVec3f";
    if (t == "Quatf") return "CccQuatf";
    return t + ver_suffix;
}

static std::string to_upper_snake(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i > 0 && std::isupper(static_cast<unsigned char>(s[i])) &&
            std::islower(static_cast<unsigned char>(s[i - 1]))) {
            out.push_back('_');
        }
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(s[i]))));
    }
    return out;
}

static std::string to_lower_snake(const std::string& s) {
    std::string out = to_upper_snake(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

class Lexer {
public:
    explicit Lexer(std::string src) : src_(std::move(src)) {}

    std::vector<Token> tokenize() {
        std::vector<Token> toks;
        while (pos_ < src_.size()) {
            skip_ws_and_comments();
            if (pos_ >= src_.size()) break;
            char c = src_[pos_];
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
                size_t start = pos_;
                while (pos_ < src_.size() &&
                       (std::isalnum(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
                    ++pos_;
                }
                toks.push_back({TokKind::Ident, src_.substr(start, pos_ - start), line_});
            } else if (std::isdigit(static_cast<unsigned char>(c))) {
                size_t start = pos_;
                while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                    ++pos_;
                }
                toks.push_back({TokKind::Number, src_.substr(start, pos_ - start), line_});
            } else if (c == '-' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '>') {
                toks.push_back({TokKind::Arrow, "->", line_});
                pos_ += 2;
            } else {
                ++pos_;
                switch (c) {
                    case '{': toks.push_back({TokKind::LBrace, "{", line_}); break;
                    case '}': toks.push_back({TokKind::RBrace, "}", line_}); break;
                    case '(': toks.push_back({TokKind::LParen, "(", line_}); break;
                    case ')': toks.push_back({TokKind::RParen, ")", line_}); break;
                    case '[': toks.push_back({TokKind::LBracket, "[", line_}); break;
                    case ']': toks.push_back({TokKind::RBracket, "]", line_}); break;
                    case ':': toks.push_back({TokKind::Colon, ":", line_}); break;
                    case ';': toks.push_back({TokKind::Semi, ";", line_}); break;
                    case ',': toks.push_back({TokKind::Comma, ",", line_}); break;
                    case '*': toks.push_back({TokKind::Star, "*", line_}); break;
                    case '@': toks.push_back({TokKind::At, "@", line_}); break;
                    default:
                        throw std::runtime_error("Line " + std::to_string(line_) +
                                                 ": unexpected character '" + std::string(1, c) + "'");
                }
            }
        }
        toks.push_back({TokKind::Eof, "", line_});
        return toks;
    }

private:
    void skip_ws_and_comments() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == '\n') { ++line_; ++pos_; }
            else if (std::isspace(static_cast<unsigned char>(c))) { ++pos_; }
            else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
                while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
            } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '*') {
                pos_ += 2;
                while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) {
                    if (src_[pos_] == '\n') ++line_;
                    ++pos_;
                }
                if (pos_ + 1 < src_.size()) pos_ += 2;
            } else {
                break;
            }
        }
    }

    std::string src_;
    size_t pos_ = 0;
    int line_ = 1;
};

class Parser {
public:
    explicit Parser(std::vector<Token> toks) : toks_(std::move(toks)) {}

    ContractAst parse() {
        ContractAst ast;
        if (peek().kind == TokKind::Ident &&
            (peek().text == "import" || peek().text == "include" || peek().text == "use")) {
            error("Layer 2 flatness violation: '" + peek().text +
                  "' is forbidden. Contracts cannot depend on other contracts.");
        }
        expect_kw("contract");
        ast.name = expect(TokKind::Ident, "contract name").text;
        if (peek().kind == TokKind::At) {
            advance();
            std::string ver = expect(TokKind::Ident, "contract version (e.g. v1)").text;
            if (ver.size() < 2 || ver[0] != 'v' ||
                !std::all_of(ver.begin() + 1, ver.end(), [](unsigned char c) { return std::isdigit(c); })) {
                error("Invalid contract version '" + ver + "'. Expected 'v1', 'v2', etc.");
            }
            ast.version = ver;
            ast.explicit_version = true;
        }
        expect(TokKind::LBrace, "'{'");

        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            if (peek().kind != TokKind::Ident) {
                error("Expected 'opaque', 'data', or 'interface', got '" + peek().text + "'");
            }
            std::string kw = peek().text;
            if (kw == "import" || kw == "include" || kw == "use") {
                error("Layer 2 flatness violation: '" + kw +
                      "' is forbidden inside contracts.");
            } else if (kw == "opaque") {
                advance();
                std::string name = expect(TokKind::Ident, "opaque handle name").text;
                expect(TokKind::Semi, "';'");
                ast.opaques.push_back(name);
                declared_opaques_.insert(name);
            } else if (kw == "data") {
                ast.structs.push_back(parse_data());
            } else if (kw == "interface") {
                ast.interfaces.push_back(parse_interface());
            } else {
                error("Unexpected keyword '" + kw + "' in contract body");
            }
        }
        expect(TokKind::RBrace, "'}'");
        if (peek().kind != TokKind::Eof) {
            error("Only one contract per file is permitted; unexpected '" + peek().text + "'");
        }
        return ast;
    }

private:
    const Token& peek(size_t offset = 0) const {
        if (idx_ + offset >= toks_.size()) return toks_.back();
        return toks_[idx_ + offset];
    }
    const Token& advance() { return toks_[idx_++]; }

    [[noreturn]] void error(const std::string& msg) const {
        throw std::runtime_error("IDL Error (line " + std::to_string(peek().line) + "): " + msg);
    }

    Token expect(TokKind kind, const std::string& desc) {
        if (peek().kind != kind) {
            error("Expected " + desc + ", got '" + peek().text + "'");
        }
        return advance();
    }

    void expect_kw(const std::string& kw) {
        if (peek().kind != TokKind::Ident || peek().text != kw) {
            error("Expected keyword '" + kw + "', got '" + peek().text + "'");
        }
        advance();
    }

    void check_forbidden_type(const std::string& t, bool is_slice) const {
        if (t == "void" || t == "any" || t == "string" || t == "bytes") {
            error("Anti-tunneling violation: untyped erasure / dynamic type '" + t +
                  "' is forbidden in Layer 2 contracts.");
        }
        if (is_slice && (t == "u8" || t == "i8")) {
            error("Anti-tunneling violation: raw byte slice '[]" + t +
                  "' is forbidden in Layer 2 contracts. Use a strongly-typed struct slice.");
        }
    }

    void validate_known_type(const std::string& t) const {
        if (kPrimitives.count(t) || declared_structs_.count(t) || declared_opaques_.count(t)) {
            return;
        }
        error("Unknown type '" + t + "'. Only built-in primitives and types declared in this contract are allowed.");
    }

    TypeRef parse_type(bool allow_slice) {
        TypeRef tr;
        if (peek().kind == TokKind::LBracket) {
            if (peek(1).kind == TokKind::RBracket) {
                if (!allow_slice) {
                    error("Slices are only allowed in interface parameters, not inside fixed-layout data structs.");
                }
                advance();
                expect(TokKind::RBracket, "']'");
                tr.is_slice = true;
                if (peek().kind == TokKind::Ident && peek().text == "const") {
                    advance();
                    tr.is_const = true;
                }
            } else {
                // Fixed-size POD array: [T; N]
                advance(); // consume '['
                if (peek().kind == TokKind::Star) {
                    error("Raw pointers ('*') are forbidden in Layer 2 contracts. Use typed slices '[]T' or 'opaque' handles.");
                }
                tr.base = expect(TokKind::Ident, "array element type").text;
                if (peek().kind == TokKind::Star) {
                    error("Raw pointer '" + tr.base + "*' is forbidden in Layer 2 contracts.");
                }
                check_forbidden_type(tr.base, false);
                validate_known_type(tr.base);
                expect(TokKind::Semi, "';' in fixed-size array '[T; N]'");
                std::string num = expect(TokKind::Number, "fixed array length").text;
                expect(TokKind::RBracket, "']'");
                tr.is_array = true;
                tr.array_len = std::stoull(num);
                if (tr.array_len == 0) error("Fixed array length must be > 0.");
                return tr;
            }
        } else if (peek().kind == TokKind::Ident && peek().text == "mut") {
            if (!allow_slice) {
                error("'mut' out-parameters are only allowed in interface methods, not inside data structs.");
            }
            advance();
            tr.is_mut_ref = true;
        }
        if (peek().kind == TokKind::Star) {
            error("Raw pointers ('*') are forbidden in Layer 2 contracts. Use typed slices '[]T' or 'opaque' handles.");
        }
        tr.base = expect(TokKind::Ident, "type name").text;
        if (peek().kind == TokKind::Star) {
            error("Raw pointer '" + tr.base + "*' is forbidden in Layer 2 contracts.");
        }
        check_forbidden_type(tr.base, tr.is_slice);
        validate_known_type(tr.base);

        if (!tr.is_slice && peek().kind == TokKind::LBracket) {
            advance();
            std::string num = expect(TokKind::Number, "fixed array length").text;
            expect(TokKind::RBracket, "']'");
            tr.is_array = true;
            tr.array_len = std::stoull(num);
            if (tr.array_len == 0) error("Fixed array length must be > 0.");
        }
        return tr;
    }

    DataStruct parse_data() {
        expect_kw("data");
        DataStruct ds;
        ds.name = expect(TokKind::Ident, "data struct name").text;
        expect(TokKind::LBrace, "'{'");
        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            Field f;
            f.name = expect(TokKind::Ident, "field name").text;
            expect(TokKind::Colon, "':'");
            f.type = parse_type(/*allow_slice=*/false);
            expect(TokKind::Semi, "';'");
            ds.fields.push_back(std::move(f));
        }
        expect(TokKind::RBrace, "'}'");
        declared_structs_.insert(ds.name);
        return ds;
    }

    InterfaceDecl parse_interface() {
        expect_kw("interface");
        InterfaceDecl iface;
        iface.name = expect(TokKind::Ident, "interface name").text;
        expect(TokKind::LBrace, "'{'");
        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            expect_kw("fn");
            Method m;
            m.name = expect(TokKind::Ident, "method name").text;
            expect(TokKind::LParen, "'('");
            while (peek().kind != TokKind::RParen && peek().kind != TokKind::Eof) {
                Field p;
                p.name = expect(TokKind::Ident, "parameter name").text;
                expect(TokKind::Colon, "':'");
                p.type = parse_type(/*allow_slice=*/true);
                m.params.push_back(std::move(p));
                if (peek().kind == TokKind::Comma) advance();
                else break;
            }
            expect(TokKind::RParen, "')'");
            if (peek().kind == TokKind::Arrow) {
                advance();
                m.ret_type = expect(TokKind::Ident, "return type").text;
                if (m.ret_type != "void") {
                    check_forbidden_type(m.ret_type, false);
                    validate_known_type(m.ret_type);
                }
            } else {
                m.ret_type = "void";
            }
            if (peek().kind == TokKind::LBrace) {
                error("Function bodies are forbidden in Layer 2 contracts.");
            }
            expect(TokKind::Semi, "';'");
            iface.methods.push_back(std::move(m));
        }
        expect(TokKind::RBrace, "'}'");
        return iface;
    }

    std::vector<Token> toks_;
    size_t idx_ = 0;
    std::set<std::string> declared_opaques_;
    std::set<std::string> declared_structs_;
};

static std::string canonicalize(const ContractAst& ast) {
    std::ostringstream oss;
    oss << "contract:" << ast.name << "@" << ast.version << "\n";
    for (const auto& op : ast.opaques) {
        oss << "opaque:" << op << "\n";
    }
    for (const auto& st : ast.structs) {
        oss << "data:" << st.name << "{";
        for (const auto& f : st.fields) {
            oss << f.name << ":" << f.type.base;
            if (f.type.is_array) oss << "[" << f.type.array_len << "]";
            oss << ";";
        }
        oss << "}\n";
    }
    for (const auto& iface : ast.interfaces) {
        oss << "interface:" << iface.name << "{";
        for (const auto& m : iface.methods) {
            oss << "fn:" << m.name << "(";
            for (const auto& p : m.params) {
                oss << p.name << ":";
                if (p.type.is_slice) oss << (p.type.is_const ? "[]const " : "[]");
                else if (p.type.is_mut_ref) oss << "mut ";
                oss << p.type.base;
                if (p.type.is_array) oss << "[" << p.type.array_len << "]";
                oss << ",";
            }
            oss << ")->" << m.ret_type << ";";
        }
        oss << "}\n";
    }
    return oss.str();
}

static std::string format_hash_bytes(const std::array<uint8_t, 32>& hash, const std::string& indent) {
    std::ostringstream oss;
    for (size_t i = 0; i < 32; ++i) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "0x%02xu", hash[i]);
        oss << buf << (i + 1 < 32 ? ", " : "");
        if ((i + 1) % 8 == 0 && i + 1 < 32) oss << "\n" << indent;
    }
    return oss.str();
}

static std::string emit_c99_header(const ContractAst& ast, const std::array<uint8_t, 32>& hash) {
    std::ostringstream oss;
    std::string upper_name = to_upper_snake(ast.name);
    std::string upper_ver = to_upper_snake(ast.version);
    std::string macro = upper_name + "_" + upper_ver;
    std::string ver_suffix = "_" + ast.version;
    std::string ns_name = to_lower_snake(ast.name);

    bool uses_l15 = false;
    for (const auto& st : ast.structs) {
        for (const auto& f : st.fields) {
            if (is_layer15_primitive(f.type.base)) uses_l15 = true;
        }
    }
    for (const auto& iface : ast.interfaces) {
        for (const auto& m : iface.methods) {
            if (is_layer15_primitive(m.ret_type)) uses_l15 = true;
            for (const auto& p : m.params) {
                if (is_layer15_primitive(p.type.base)) uses_l15 = true;
            }
        }
    }

    oss << "/* Generated by ccc_idl — DO NOT EDIT.\n"
        << " * Contract: " << ast.name << " @ " << ast.version << "\n"
        << " * Canonical AST SHA-256: " << Sha256::to_hex(hash) << "\n"
        << " */\n"
        << "#pragma once\n\n"
        << "#include <stdbool.h>\n"
        << "#include <stddef.h>\n"
        << "#include <stdint.h>\n";
    if (uses_l15) {
        oss << "#include \"ccc/primitives.h\"\n";
    }
    oss << "\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";

    oss << "#define " << macro << "_CONTRACT_NAME    \"" << ast.name << "\"\n"
        << "#define " << macro << "_CONTRACT_VERSION \"" << ast.version << "\"\n"
        << "#define " << macro << "_CONTRACT_SHA256_INIT { \\\n    ";
    for (size_t i = 0; i < 32; ++i) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "0x%02xu", hash[i]);
        oss << buf << (i + 1 < 32 ? ", " : "");
        if ((i + 1) % 8 == 0 && i + 1 < 32) oss << "\\\n    ";
    }
    oss << " }\n"
        << "#define " << macro << "_CONTRACT_REF \\\n"
        << "    { " << macro << "_CONTRACT_NAME, " << macro << "_CONTRACT_VERSION, "
        << macro << "_CONTRACT_SHA256_INIT }\n\n";

    oss << "#ifdef __cplusplus\nstatic constexpr uint8_t " << macro << "_CONTRACT_SHA256[32] = {\n#else\n"
        << "static const uint8_t " << macro << "_CONTRACT_SHA256[32] = {\n#endif\n    "
        << format_hash_bytes(hash, "    ") << "\n};\n\n";

    for (const auto& op : ast.opaques) {
        oss << "typedef struct " << op << ver_suffix << "_Opaque* " << op << ver_suffix << ";\n";
    }
    if (!ast.opaques.empty()) oss << "\n";

    for (const auto& st : ast.structs) {
        oss << "typedef struct {\n";
        for (const auto& f : st.fields) {
            oss << "    " << to_c_type(f.type.base, ver_suffix) << " " << f.name;
            if (f.type.is_array) oss << "[" << f.type.array_len << "]";
            oss << ";\n";
        }
        oss << "} " << st.name << ver_suffix << ";\n\n";
    }

    for (const auto& iface : ast.interfaces) {
        oss << "typedef struct {\n";
        for (const auto& m : iface.methods) {
            oss << "    " << to_c_type(m.ret_type, ver_suffix) << " (*" << m.name << ")(";
            for (size_t i = 0; i < m.params.size(); ++i) {
                const auto& p = m.params[i];
                if (i > 0) oss << ", ";
                if (p.type.is_slice) {
                    oss << (p.type.is_const ? "const " : "") << to_c_type(p.type.base, ver_suffix)
                        << "* " << p.name << "_data, size_t " << p.name << "_len";
                } else if (p.type.is_mut_ref) {
                    oss << to_c_type(p.type.base, ver_suffix) << "* " << p.name;
                } else {
                    oss << to_c_type(p.type.base, ver_suffix) << " " << p.name;
                }
            }
            oss << ");\n";
        }
        oss << "} " << iface.name << ver_suffix << ";\n\n";
    }

    oss << "#ifdef __cplusplus\n}\n\n";

    // Zero-cost C++ provider ADL bindings (global namespace so ADL finds them via C vtable type)
    for (const auto& iface : ast.interfaces) {
        std::string c_iface = iface.name + ver_suffix;
        oss << "template <typename CccImpl>\n"
            << "inline const " << c_iface << "* ccc_bind_vtable(const " << c_iface << "*, CccImpl*) {\n"
            << "    struct Adapter {\n";
        for (const auto& m : iface.methods) {
            oss << "        static " << to_c_type(m.ret_type, ver_suffix) << " " << m.name << "(";
            for (size_t i = 0; i < m.params.size(); ++i) {
                const auto& p = m.params[i];
                if (i > 0) oss << ", ";
                if (p.type.is_slice) {
                    oss << (p.type.is_const ? "const " : "") << to_c_type(p.type.base, ver_suffix)
                        << "* " << p.name << "_data, size_t " << p.name << "_len";
                } else if (p.type.is_mut_ref) {
                    oss << to_c_type(p.type.base, ver_suffix) << "* " << p.name;
                } else {
                    oss << to_c_type(p.type.base, ver_suffix) << " " << p.name;
                }
            }
            oss << ") {\n"
                << "            ";
            if (m.ret_type != "void") oss << "return ";
            std::string self_name = m.params.empty() ? "nullptr" : m.params[0].name;
            oss << "reinterpret_cast<CccImpl*>(" << self_name << ")->" << m.name << "(";
            for (size_t i = 1; i < m.params.size(); ++i) {
                const auto& p = m.params[i];
                if (i > 1) oss << ", ";
                if (p.type.is_slice) {
                    oss << p.name << "_data, " << p.name << "_len";
                } else {
                    oss << p.name;
                }
            }
            oss << ");\n"
                << "        }\n";
        }
        oss << "    };\n"
            << "    static constexpr " << c_iface << " kVtable = { ";
        for (size_t i = 0; i < iface.methods.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << "&Adapter::" << iface.methods[i].name;
        }
        oss << " };\n"
            << "    return &kVtable;\n"
            << "}\n\n";
    }

    // Ergonomic C++ versioned namespace (prevents ODR violations in adapters while
    // enabling 1-line file-level aliases like `using namespace point_cloud::v2;`)
    oss << "namespace " << ns_name << "::" << ast.version << " {\n";
    for (const auto& op : ast.opaques) {
        oss << "using " << op << " = ::" << op << ver_suffix << ";\n";
    }
    for (const auto& st : ast.structs) {
        oss << "using " << st.name << " = ::" << st.name << ver_suffix << ";\n";
    }
    for (const auto& iface : ast.interfaces) {
        oss << "using " << iface.name << " = ::" << iface.name << ver_suffix << ";\n";
    }
    // Zero-cost inline Client wrappers (`client.method(...)` instead of `ref.vtable->method(ref.self, ...)`)
    for (const auto& iface : ast.interfaces) {
        if (iface.methods.empty() || iface.methods[0].params.empty()) continue;
        std::string handle_type = iface.methods[0].params[0].type.base;
        oss << "\nstruct " << iface.name << "Client {\n"
            << "    using Vtable = " << iface.name << ";\n"
            << "    using Handle = " << handle_type << ";\n"
            << "    const Vtable* vtable = nullptr;\n"
            << "    Handle self = nullptr;\n"
            << "    void* (*enter_scope)(void*, void*) = nullptr;\n"
            << "    void (*leave_scope)(void*, void*) = nullptr;\n"
            << "    void* host_ctx = nullptr;\n"
            << "    void* owner = nullptr;\n\n"
            << "    bool valid() const { return vtable != nullptr; }\n"
            << "    explicit operator bool() const { return valid(); }\n";
        for (const auto& m : iface.methods) {
            oss << "\n    " << to_c_type(m.ret_type, ver_suffix) << " " << m.name << "(";
            for (size_t i = 1; i < m.params.size(); ++i) {
                const auto& p = m.params[i];
                if (i > 1) oss << ", ";
                if (p.type.is_slice) {
                    oss << (p.type.is_const ? "const " : "") << to_c_type(p.type.base, ver_suffix)
                        << "* " << p.name << "_data, size_t " << p.name << "_len";
                } else if (p.type.is_mut_ref) {
                    oss << to_c_type(p.type.base, ver_suffix) << "* " << p.name;
                } else {
                    oss << to_c_type(p.type.base, ver_suffix) << " " << p.name;
                }
            }
            oss << ") const {\n"
                << "        const bool ccc_has_scope = (enter_scope && leave_scope && owner);\n"
                << "        void* ccc_prev = ccc_has_scope ? enter_scope(host_ctx, owner) : nullptr;\n";
            if (m.ret_type != "void") {
                oss << "        " << to_c_type(m.ret_type, ver_suffix) << " ccc_ret = vtable->" << m.name << "(self";
            } else {
                oss << "        vtable->" << m.name << "(self";
            }
            for (size_t i = 1; i < m.params.size(); ++i) {
                const auto& p = m.params[i];
                if (p.type.is_slice) {
                    oss << ", " << p.name << "_data, " << p.name << "_len";
                } else {
                    oss << ", " << p.name;
                }
            }
            oss << ");\n"
                << "        if (ccc_has_scope) leave_scope(host_ctx, ccc_prev);\n";
            if (m.ret_type != "void") {
                oss << "        return ccc_ret;\n";
            }
            oss << "    }\n";
        }
        oss << "};\n";
    }
    oss << "} // namespace " << ns_name << "::" << ast.version << "\n";
    oss << "#endif\n";
    return oss.str();
}

static ContractAst parse_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) throw std::runtime_error("Cannot open IDL file: " + path);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    Lexer lex(ss.str());
    Parser parser(lex.tokenize());
    return parser.parse();
}

static std::map<std::pair<std::string, std::string>, std::string> load_lockfile(const std::string& path) {
    std::map<std::pair<std::string, std::string>, std::string> locked;
    std::ifstream ifs(path);
    if (!ifs) return locked;
    std::string line;
    int lineno = 0;
    while (std::getline(ifs, line)) {
        ++lineno;
        auto hash_pos = line.find('#');
        if (hash_pos != std::string::npos) line = line.substr(0, hash_pos);
        std::istringstream iss(line);
        std::string name, ver, hex;
        if (!(iss >> name)) continue;
        if (!(iss >> ver >> hex)) {
            throw std::runtime_error("Malformed contracts.lock at line " + std::to_string(lineno));
        }
        locked[{name, ver}] = hex;
    }
    return locked;
}

static void verify_against_lock(const ContractAst& ast,
                                const std::array<uint8_t, 32>& hash,
                                const std::map<std::pair<std::string, std::string>, std::string>& locked) {
    auto it = locked.find({ast.name, ast.version});
    if (it != locked.end()) {
        std::string actual = Sha256::to_hex(hash);
        if (actual != it->second) {
            throw std::runtime_error(
                "Contract immutability violation: '" + ast.name + "@" + ast.version +
                "' was modified in place (locked=" + it->second + ", actual=" + actual +
                "). Bump the contract version (e.g. @ v2) instead of mutating a locked contract.");
        }
    }
}

static const InterfaceDecl& select_bridge_interface(const ContractAst& ast,
                                                   const std::string& interface_name) {
    if (!interface_name.empty()) {
        for (const auto& iface : ast.interfaces) {
            if (iface.name == interface_name) {
                if (iface.methods.empty()) {
                    throw std::runtime_error(
                        "--emit-bridge: selected interface '" + interface_name + "' has no methods.");
                }
                return iface;
            }
        }
        throw std::runtime_error(
            "--emit-bridge: interface '" + interface_name + "' not found in contract '" + ast.name + "'.");
    }
    if (ast.interfaces.size() != 1 || ast.interfaces[0].methods.empty()) {
        throw std::runtime_error(
            "--emit-bridge requires a contract with a single interface (or pass --interface <Name>).");
    }
    return ast.interfaces[0];
}

enum class BridgeKind {
    SinglePush,
    MultiPush,
    SnapshotPull,
};

static BridgeKind classify_bridge_interface(const InterfaceDecl& iface) {
    // Check if single-method latest-snapshot pull: fn <name>(self: Handle, out: mut Pod) -> bool
    if (iface.methods.size() == 1) {
        const auto& m = iface.methods[0];
        if (m.params.size() == 2 && m.params[1].type.is_mut_ref &&
            !m.params[1].type.is_slice && !m.params[1].type.is_array &&
            m.ret_type == "bool") {
            return BridgeKind::SnapshotPull;
        }
    }
    // Otherwise validate all methods are push methods: fn <name>(self: Handle, msg: Pod) -> bool|void
    for (const auto& m : iface.methods) {
        if (m.params.size() != 2) {
            throw std::runtime_error(
                "--emit-bridge: method '" + m.name +
                "' must have signature fn <name>(self: <Handle>, msg: <PodStruct>) -> bool|void "
                "or (for pull) fn <name>(self: <Handle>, out: mut <PodStruct>) -> bool.");
        }
        const auto& p = m.params[1];
        if (p.type.is_slice || p.type.is_mut_ref || p.type.is_array) {
            throw std::runtime_error(
                "--emit-bridge: push method '" + m.name +
                "' payload parameter must be a fixed-layout POD data struct passed by value.");
        }
        if (m.ret_type != "bool" && m.ret_type != "void") {
            throw std::runtime_error(
                "--emit-bridge: push method '" + m.name + "' must return 'bool' or 'void'.");
        }
    }
    return (iface.methods.size() == 1) ? BridgeKind::SinglePush : BridgeKind::MultiPush;
}

static void emit_multi_envelope_struct(std::ostringstream& oss, const InterfaceDecl& iface) {
    oss << "struct CccBridgeEnvelope {\n"
        << "    uint32_t tag;\n"
        << "    union {\n";
    for (size_t i = 0; i < iface.methods.size(); ++i) {
        oss << "        " << iface.methods[i].params[1].type.base << " m" << i << ";\n";
    }
    oss << "    } payload;\n"
        << "};\n\n";
}

static std::string emit_bridge_tx_cpp(const ContractAst& ast,
                                      const std::string& header_name,
                                      const std::string& interface_name = "") {
    const auto& iface = select_bridge_interface(ast, interface_name);
    const BridgeKind kind = classify_bridge_interface(iface);

    std::string upper_macro = to_upper_snake(ast.name) + "_" + to_upper_snake(ast.version);
    std::string ns = to_lower_snake(ast.name) + "::" + ast.version;
    std::string plugin_name = to_lower_snake(ast.name) + "_tx";

    std::ostringstream oss;
    oss << "/* Generated by ccc_idl --emit-bridge-tx — DO NOT EDIT.\n"
        << " * Auto-generated cross-thread SPSC sender bridge for " << ast.name << "@" << ast.version << "\n"
        << " */\n"
        << "#include \"ccc/plugin_cpp.hpp\"\n"
        << "#include \"" << header_name << "\"\n\n"
        << "using namespace " << ns << ";\n\n";

    if (kind == BridgeKind::SnapshotPull) {
        const auto& m = iface.methods[0];
        const auto& self_p = m.params[0];
        const auto& out_p  = m.params[1];
        oss << "struct CccGeneratedPullTxBridge {\n"
            << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
            << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
            << "    static constexpr auto interfaces() {\n"
            << "        return ccc::interfaces(\n"
            << "            ccc::uses(\"source_in\", " << upper_macro << "_CONTRACT_REF),\n"
            << "            ccc::transport::out_slot<" << out_p.type.base << ">(\"wire_out\", " << upper_macro << "_CONTRACT_REF)\n"
            << "        );\n"
            << "    }\n\n"
            << "    ccc::InterfaceRef<" << iface.name << ", " << self_p.type.base << "> source;\n"
            << "    ccc::transport::Sender<" << out_p.type.base << "> out;\n\n"
            << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
            << "        source = ctx.use<" << iface.name << ", " << self_p.type.base << ">(\"source_in\");\n"
            << "        out = ctx.sender<" << out_p.type.base << ">(\"wire_out\");\n"
            << "        return source.valid() && out.valid();\n"
            << "    }\n\n"
            << "    void tick(ccc::Context&) {\n"
            << "        " << out_p.type.base << " val{};\n"
            << "        void* prev_scope = source.enter_scope();\n"
            << "        bool got = source.vtable->" << m.name << "(source.self, &val);\n"
            << "        source.leave_scope(prev_scope);\n"
            << "        if (got) {\n"
            << "            (void)out.push(val);\n"
            << "        }\n"
            << "    }\n"
            << "};\n\n"
            << "CCC_REGISTER_PLUGIN(CccGeneratedPullTxBridge)\n";
        return oss.str();
    }

    if (kind == BridgeKind::SinglePush) {
        const auto& m = iface.methods[0];
        const auto& self_p = m.params[0];
        const auto& msg_p  = m.params[1];
        oss << "struct CccGeneratedTxBridge {\n"
            << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
            << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
            << "    static constexpr auto interfaces() {\n"
            << "        return ccc::interfaces(\n"
            << "            ccc::provides(\"sink_in\", " << upper_macro << "_CONTRACT_REF),\n"
            << "            ccc::transport::out_slot<" << msg_p.type.base << ">(\"wire_out\", " << upper_macro << "_CONTRACT_REF)\n"
            << "        );\n"
            << "    }\n\n"
            << "    ccc::transport::Sender<" << msg_p.type.base << "> out;\n\n"
            << "    static " << m.ret_type << " " << m.name << "_impl(" << self_p.type.base
            << " self_h, " << msg_p.type.base << " msg) {\n"
            << "        auto* self = reinterpret_cast<CccGeneratedTxBridge*>(self_h);\n";
        if (m.ret_type == "bool") {
            oss << "        return self && self->out.push(msg);\n";
        } else {
            oss << "        if (self) (void)self->out.push(msg);\n";
        }
        oss << "    }\n\n"
            << "    static constexpr " << iface.name << " kVtable = { &" << m.name << "_impl };\n\n"
            << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
            << "        out = ctx.sender<" << msg_p.type.base << ">(\"wire_out\");\n"
            << "        return out.valid() && ctx.provide(\"sink_in\", &kVtable, this);\n"
            << "    }\n"
            << "};\n\n"
            << "CCC_REGISTER_PLUGIN(CccGeneratedTxBridge)\n";
        return oss.str();
    }

    // MultiPush: tagged-union POD envelope
    emit_multi_envelope_struct(oss, iface);
    oss << "struct CccGeneratedTxBridge {\n"
        << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
        << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
        << "    static constexpr auto interfaces() {\n"
        << "        return ccc::interfaces(\n"
        << "            ccc::provides(\"sink_in\", " << upper_macro << "_CONTRACT_REF),\n"
        << "            ccc::transport::out_slot<CccBridgeEnvelope>(\"wire_out\", " << upper_macro << "_CONTRACT_REF)\n"
        << "        );\n"
        << "    }\n\n"
        << "    ccc::transport::Sender<CccBridgeEnvelope> out;\n\n";
    for (size_t i = 0; i < iface.methods.size(); ++i) {
        const auto& m = iface.methods[i];
        oss << "    static " << m.ret_type << " " << m.name << "_impl(" << m.params[0].type.base
            << " self_h, " << m.params[1].type.base << " msg) {\n"
            << "        auto* self = reinterpret_cast<CccGeneratedTxBridge*>(self_h);\n"
            << "        if (!self) return" << (m.ret_type == "bool" ? " false" : "") << ";\n"
            << "        CccBridgeEnvelope env{};\n"
            << "        env.tag = " << i << "u;\n"
            << "        env.payload.m" << i << " = msg;\n";
        if (m.ret_type == "bool") {
            oss << "        return self->out.push(env);\n";
        } else {
            oss << "        (void)self->out.push(env);\n";
        }
        oss << "    }\n\n";
    }
    oss << "    static constexpr " << iface.name << " kVtable = { ";
    for (size_t i = 0; i < iface.methods.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << "&" << iface.methods[i].name << "_impl";
    }
    oss << " };\n\n"
        << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
        << "        out = ctx.sender<CccBridgeEnvelope>(\"wire_out\");\n"
        << "        return out.valid() && ctx.provide(\"sink_in\", &kVtable, this);\n"
        << "    }\n"
        << "};\n\n"
        << "CCC_REGISTER_PLUGIN(CccGeneratedTxBridge)\n";
    return oss.str();
}

static std::string emit_bridge_rx_cpp(const ContractAst& ast,
                                      const std::string& header_name,
                                      const std::string& interface_name = "") {
    const auto& iface = select_bridge_interface(ast, interface_name);
    const BridgeKind kind = classify_bridge_interface(iface);

    std::string upper_macro = to_upper_snake(ast.name) + "_" + to_upper_snake(ast.version);
    std::string ns = to_lower_snake(ast.name) + "::" + ast.version;
    std::string plugin_name = to_lower_snake(ast.name) + "_rx";

    std::ostringstream oss;
    oss << "/* Generated by ccc_idl --emit-bridge-rx — DO NOT EDIT.\n"
        << " * Auto-generated cross-thread SPSC receiver bridge for " << ast.name << "@" << ast.version << "\n"
        << " */\n"
        << "#include \"ccc/plugin_cpp.hpp\"\n"
        << "#include \"" << header_name << "\"\n\n"
        << "using namespace " << ns << ";\n\n";

    if (kind == BridgeKind::SnapshotPull) {
        const auto& m = iface.methods[0];
        const auto& self_p = m.params[0];
        const auto& out_p  = m.params[1];
        oss << "struct CccGeneratedPullRxBridge {\n"
            << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
            << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
            << "    static constexpr auto interfaces() {\n"
            << "        return ccc::interfaces(\n"
            << "            ccc::transport::in_slot<" << out_p.type.base << ">(\"wire_in\", " << upper_macro << "_CONTRACT_REF),\n"
            << "            ccc::provides(\"source_out\", " << upper_macro << "_CONTRACT_REF)\n"
            << "        );\n"
            << "    }\n\n"
            << "    ccc::transport::Receiver<" << out_p.type.base << "> in;\n"
            << "    " << out_p.type.base << " cached{};\n"
            << "    bool has_cached = false;\n\n"
            << "    void drain_latest() {\n"
            << "        " << out_p.type.base << " tmp{};\n"
            << "        while (in.try_pop(tmp)) {\n"
            << "            cached = tmp;\n"
            << "            has_cached = true;\n"
            << "        }\n"
            << "    }\n\n"
            << "    static bool " << m.name << "_impl(" << self_p.type.base
            << " self_h, " << out_p.type.base << "* out_val) {\n"
            << "        auto* self = reinterpret_cast<CccGeneratedPullRxBridge*>(self_h);\n"
            << "        if (!self || !out_val) return false;\n"
            << "        self->drain_latest();\n"
            << "        if (!self->has_cached) return false;\n"
            << "        *out_val = self->cached;\n"
            << "        return true;\n"
            << "    }\n\n"
            << "    static constexpr " << iface.name << " kVtable = { &" << m.name << "_impl };\n\n"
            << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
            << "        in = ctx.receiver<" << out_p.type.base << ">(\"wire_in\");\n"
            << "        return in.valid() && ctx.provide(\"source_out\", &kVtable, this);\n"
            << "    }\n\n"
            << "    void tick(ccc::Context&) {\n"
            << "        drain_latest();\n"
            << "    }\n"
            << "};\n\n"
            << "CCC_REGISTER_PLUGIN(CccGeneratedPullRxBridge)\n";
        return oss.str();
    }

    if (kind == BridgeKind::SinglePush) {
        const auto& m = iface.methods[0];
        const auto& self_p = m.params[0];
        const auto& msg_p  = m.params[1];
        oss << "struct CccGeneratedRxBridge {\n"
            << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
            << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
            << "    static constexpr auto interfaces() {\n"
            << "        return ccc::interfaces(\n"
            << "            ccc::transport::in_slot<" << msg_p.type.base << ">(\"wire_in\", " << upper_macro << "_CONTRACT_REF),\n"
            << "            ccc::uses(\"sink_out\", " << upper_macro << "_CONTRACT_REF)\n"
            << "        );\n"
            << "    }\n\n"
            << "    ccc::transport::Receiver<" << msg_p.type.base << "> in;\n"
            << "    ccc::InterfaceRef<" << iface.name << ", " << self_p.type.base << "> sink;\n\n"
            << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
            << "        in = ctx.receiver<" << msg_p.type.base << ">(\"wire_in\");\n"
            << "        sink = ctx.use<" << iface.name << ", " << self_p.type.base << ">(\"sink_out\");\n"
            << "        return in.valid() && sink.valid();\n"
            << "    }\n\n"
            << "    void tick(ccc::Context&) {\n"
            << "        " << msg_p.type.base << " msg{};\n"
            << "        while (in.try_pop(msg)) {\n"
            << "            void* prev_scope = sink.enter_scope();\n"
            << "            (void)sink.vtable->" << m.name << "(sink.self, msg);\n"
            << "            sink.leave_scope(prev_scope);\n"
            << "        }\n"
            << "    }\n"
            << "};\n\n"
            << "CCC_REGISTER_PLUGIN(CccGeneratedRxBridge)\n";
        return oss.str();
    }

    // MultiPush: tagged-union POD envelope + switch dispatch
    const auto& self_p = iface.methods[0].params[0];
    emit_multi_envelope_struct(oss, iface);
    oss << "struct CccGeneratedRxBridge {\n"
        << "    static constexpr const char* kName = \"" << plugin_name << "\";\n"
        << "    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;\n\n"
        << "    static constexpr auto interfaces() {\n"
        << "        return ccc::interfaces(\n"
        << "            ccc::transport::in_slot<CccBridgeEnvelope>(\"wire_in\", " << upper_macro << "_CONTRACT_REF),\n"
        << "            ccc::uses(\"sink_out\", " << upper_macro << "_CONTRACT_REF)\n"
        << "        );\n"
        << "    }\n\n"
        << "    ccc::transport::Receiver<CccBridgeEnvelope> in;\n"
        << "    ccc::InterfaceRef<" << iface.name << ", " << self_p.type.base << "> sink;\n\n"
        << "    bool init(ccc::Context& ctx, ccc::Config&) {\n"
        << "        in = ctx.receiver<CccBridgeEnvelope>(\"wire_in\");\n"
        << "        sink = ctx.use<" << iface.name << ", " << self_p.type.base << ">(\"sink_out\");\n"
        << "        return in.valid() && sink.valid();\n"
        << "    }\n\n"
        << "    void tick(ccc::Context&) {\n"
        << "        CccBridgeEnvelope env{};\n"
        << "        while (in.try_pop(env)) {\n"
        << "            void* prev_scope = sink.enter_scope();\n"
        << "            switch (env.tag) {\n";
    for (size_t i = 0; i < iface.methods.size(); ++i) {
        oss << "                case " << i << "u: (void)sink.vtable->" << iface.methods[i].name
            << "(sink.self, env.payload.m" << i << "); break;\n";
    }
    oss << "                default: break;\n"
        << "            }\n"
        << "            sink.leave_scope(prev_scope);\n"
        << "        }\n"
        << "    }\n"
        << "};\n\n"
        << "CCC_REGISTER_PLUGIN(CccGeneratedRxBridge)\n";
    return oss.str();
}

} // namespace ccc::idl

#ifndef CCC_IDL_NO_MAIN
int main(int argc, char** argv) {
    try {
        if (argc < 3) {
            std::cerr << "Usage:\n"
                      << "  ccc_idl <input.idl> -o <output.h> [--lock <contracts.lock>]\n"
                      << "  ccc_idl <input.idl> --emit-bridge-tx <tx.cpp> --emit-bridge-rx <rx.cpp> --header <name.h> [--interface <Name>] [--lock <contracts.lock>]\n"
                      << "  ccc_idl --allowlist <output_allowlist.h> [--lock <contracts.lock>] <c1.idl> ...\n"
                      << "  ccc_idl --print-hash <c1.idl> [<c2.idl> ...]\n"
                      << "  ccc_idl --update-lock <contracts.lock> <c1.idl> [<c2.idl> ...]\n"
                      << "  ccc_idl --hash-file <input_file> <MACRO_PREFIX> -o <output.h>\n";
            return 1;
        }

        std::string arg1 = argv[1];

        if (arg1 == "--print-hash") {
            for (int i = 2; i < argc; ++i) {
                auto ast = ccc::idl::parse_file(argv[i]);
                auto hash = ccc::Sha256::hash(ccc::idl::canonicalize(ast));
                std::cout << ast.name << " " << ast.version << " " << ccc::Sha256::to_hex(hash) << "\n";
            }
            return 0;
        }

        if (arg1 == "--update-lock") {
            if (argc < 4) {
                std::cerr << "Usage: ccc_idl --update-lock <contracts.lock> <c1.idl> [<c2.idl> ...]\n";
                return 1;
            }
            std::string lock_path = argv[2];
            auto locked = ccc::idl::load_lockfile(lock_path);
            std::map<std::pair<std::string, std::string>, std::string> batch;
            for (int i = 3; i < argc; ++i) {
                auto ast = ccc::idl::parse_file(argv[i]);
                auto hash = ccc::Sha256::hash(ccc::idl::canonicalize(ast));
                std::string hex = ccc::Sha256::to_hex(hash);
                auto key = std::make_pair(ast.name, ast.version);
                if (batch.count(key) && batch[key] != hex) {
                    throw std::runtime_error("Duplicate contract (" + ast.name + "@" + ast.version +
                                             ") with conflicting SHA-256 hashes in --update-lock!");
                }
                batch[key] = hex;
                locked[key] = hex;
            }
            size_t max_name_len = 0;
            for (const auto& [k, _] : locked) {
                if (k.first.size() > max_name_len) max_name_len = k.first.size();
            }
            std::ofstream ofs(lock_path);
            if (!ofs) throw std::runtime_error("Cannot write lockfile: " + lock_path);
            ofs << "# ccc Layer 2 Contract Immutability Lockfile\n"
                << "# Format: <ContractName> <version> <canonical_ast_sha256>\n"
                << "# Modifying an existing locked contract in place fails ccc_idl compilation immediately.\n";
            for (const auto& [k, hex] : locked) {
                ofs << k.first;
                size_t pad = (max_name_len >= k.first.size()) ? (max_name_len - k.first.size() + 1) : 1;
                ofs << std::string(pad, ' ') << k.second << " " << hex << "\n";
            }
            return 0;
        }

        if (arg1 == "--hash-file") {
            if (argc != 6 || std::string(argv[4]) != "-o") {
                std::cerr << "Usage: ccc_idl --hash-file <input_file> <MACRO_PREFIX> -o <output.h>\n";
                return 1;
            }
            std::ifstream ifs(argv[2], std::ios::binary);
            if (!ifs) throw std::runtime_error("Cannot open file to hash: " + std::string(argv[2]));
            std::ostringstream ss;
            ss << ifs.rdbuf();
            auto hash = ccc::Sha256::hash(ss.str());
            std::string macro = argv[3];
            std::ofstream ofs(argv[5]);
            if (!ofs) throw std::runtime_error("Cannot write hash header: " + std::string(argv[5]));
            ofs << "/* Generated by ccc_idl --hash-file — DO NOT EDIT.\n"
                << " * Source: " << argv[2] << "\n"
                << " * SHA-256: " << ccc::Sha256::to_hex(hash) << "\n"
                << " */\n#pragma once\n\n"
                << "#define " << macro << "_SHA256_INIT { \\\n    ";
            for (size_t i = 0; i < 32; ++i) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "0x%02xu", hash[i]);
                ofs << buf << (i + 1 < 32 ? ", " : "");
                if ((i + 1) % 8 == 0 && i + 1 < 32) ofs << "\\\n    ";
            }
            ofs << " }\n";
            return 0;
        }

        if (arg1 == "--allowlist") {
            if (argc < 4) {
                std::cerr << "ccc_idl --allowlist requires output path and at least one .idl file\n";
                return 1;
            }
            std::string out_path = argv[2];
            std::string lock_path;
            std::vector<std::string> idl_files;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (a == "--lock" && i + 1 < argc) {
                    lock_path = argv[++i];
                } else {
                    idl_files.push_back(a);
                }
            }
            auto locked = lock_path.empty() ? std::map<std::pair<std::string, std::string>, std::string>{}
                                            : ccc::idl::load_lockfile(lock_path);

            std::ostringstream oss;
            oss << "/* Generated by ccc_idl --allowlist — DO NOT EDIT. */\n"
                << "#pragma once\n"
                << "#include <stddef.h>\n"
                << "#include <stdint.h>\n\n"
                << "typedef struct {\n"
                << "    const char* name;\n"
                << "    const char* version;\n"
                << "    uint8_t sha256[32];\n"
                << "    const char* canonical_schema;\n"
                << "} CccApprovedContract;\n\n"
                << "static const CccApprovedContract CCC_APPROVED_CONTRACTS[] = {\n";

            std::map<std::pair<std::string, std::string>, std::string> seen;
            size_t count = 0;
            for (const auto& path : idl_files) {
                auto ast = ccc::idl::parse_file(path);
                std::string canon = ccc::idl::canonicalize(ast);
                auto hash = ccc::Sha256::hash(canon);
                ccc::idl::verify_against_lock(ast, hash, locked);
                std::string hex = ccc::Sha256::to_hex(hash);
                auto key = std::make_pair(ast.name, ast.version);
                if (seen.count(key) && seen[key] != hex) {
                    throw std::runtime_error("Duplicate contract (" + ast.name + "@" + ast.version +
                                             ") with conflicting SHA-256 hashes!");
                }
                seen[key] = hex;

                std::string escaped;
                escaped.reserve(canon.size() + 16);
                for (char c : canon) {
                    if (c == '\\') escaped += "\\\\";
                    else if (c == '"') escaped += "\\\"";
                    else if (c == '\n') escaped += "\\n";
                    else escaped.push_back(c);
                }

                oss << "    { \"" << ast.name << "\", \"" << ast.version << "\", { ";
                for (size_t b = 0; b < 32; ++b) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "0x%02xu", hash[b]);
                    oss << buf << (b + 1 < 32 ? ", " : "");
                }
                oss << " }, \"" << escaped << "\" },\n";
                ++count;
            }
            oss << "};\n"
                << "static const size_t CCC_APPROVED_CONTRACT_COUNT = " << count << ";\n";

            std::ofstream ofs(out_path);
            if (!ofs) throw std::runtime_error("Cannot write allowlist header: " + out_path);
            ofs << oss.str();
            return 0;
        }

        // Single-file mode: header generation and/or async tx/rx bridge generation
        std::string in_path = arg1;
        std::string out_path;
        std::string lock_path;
        std::string bridge_tx_path;
        std::string bridge_rx_path;
        std::string bridge_header;
        std::string bridge_interface;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-o" && i + 1 < argc) {
                out_path = argv[++i];
            } else if (a == "--lock" && i + 1 < argc) {
                lock_path = argv[++i];
            } else if (a == "--emit-bridge-tx" && i + 1 < argc) {
                bridge_tx_path = argv[++i];
            } else if (a == "--emit-bridge-rx" && i + 1 < argc) {
                bridge_rx_path = argv[++i];
            } else if (a == "--header" && i + 1 < argc) {
                bridge_header = argv[++i];
            } else if (a == "--interface" && i + 1 < argc) {
                bridge_interface = argv[++i];
            } else {
                std::cerr << "Unknown argument: " << a << "\n";
                return 1;
            }
        }
        if (out_path.empty() && bridge_tx_path.empty() && bridge_rx_path.empty()) {
            std::cerr << "Usage: ccc_idl <input.idl> -o <output.h> [--lock <contracts.lock>]\n";
            return 1;
        }
        auto ast = ccc::idl::parse_file(in_path);
        auto hash = ccc::Sha256::hash(ccc::idl::canonicalize(ast));
        if (!lock_path.empty()) {
            auto locked = ccc::idl::load_lockfile(lock_path);
            ccc::idl::verify_against_lock(ast, hash, locked);
        }
        if (!out_path.empty()) {
            std::ofstream ofs(out_path);
            if (!ofs) throw std::runtime_error("Cannot write output header: " + out_path);
            ofs << ccc::idl::emit_c99_header(ast, hash);
        }
        if (!bridge_tx_path.empty()) {
            if (bridge_header.empty()) throw std::runtime_error("--emit-bridge-tx requires --header <name.h>");
            std::ofstream ofs(bridge_tx_path);
            if (!ofs) throw std::runtime_error("Cannot write bridge tx source: " + bridge_tx_path);
            ofs << ccc::idl::emit_bridge_tx_cpp(ast, bridge_header, bridge_interface);
        }
        if (!bridge_rx_path.empty()) {
            if (bridge_header.empty()) throw std::runtime_error("--emit-bridge-rx requires --header <name.h>");
            std::ofstream ofs(bridge_rx_path);
            if (!ofs) throw std::runtime_error("Cannot write bridge rx source: " + bridge_rx_path);
            ofs << ccc::idl::emit_bridge_rx_cpp(ast, bridge_header, bridge_interface);
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
#endif // CCC_IDL_NO_MAIN
