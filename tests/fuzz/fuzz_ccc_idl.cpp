#define CCC_IDL_NO_MAIN
#include "../../tools/ccc_idl/main.cpp"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 16384) return 0; // Keep fuzz inputs bounded
    std::string src(reinterpret_cast<const char*>(data), size);
    try {
        ccc::idl::Lexer lex(src);
        auto toks = lex.tokenize();
        ccc::idl::Parser parser(std::move(toks));
        auto ast = parser.parse();
        std::string canon = ccc::idl::canonicalize(ast);
        auto hash = ccc::Sha256::hash(canon);
        (void)ccc::idl::emit_c99_header(ast, hash);
        if (ast.interfaces.size() == 1 && !ast.interfaces[0].methods.empty()) {
            try {
                (void)ccc::idl::emit_bridge_tx_cpp(ast, "fuzz.h");
                (void)ccc::idl::emit_bridge_rx_cpp(ast, "fuzz.h");
            } catch (const std::exception&) {
                // Expected for non-bridgeable interface signatures
            }
        }
    } catch (const std::exception&) {
        // Expected on invalid IDL syntax / guardrail rejections
    }
    return 0;
}
