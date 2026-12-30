#include "vst_gml_compiler.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace vstmod {

void populate_gm_builtins(AssetLookup& a) {
    // Full GM 2024.14 built-in functions (2984), built-in variables (180), and engine arrays (18) from BuiltinList.cs
#include "gm_builtin_funcs.inc"
    for (const char* v : GM_BUILTIN_VARS) a.builtin_vars[v] = -6;
    for (const char* v : GM_BUILTIN_ARRAY_VARS) { a.builtin_vars[v] = -6; a.builtin_array_vars.insert(v); }
    for (const char* fn : GM_BUILTIN_FUNCS) a.builtin_funcs.insert(fn);

    // Full GM 2024.14 official built-in constants (990 entries from BuiltinList.cs)
    auto& c = a.builtin_consts;
    auto& dc = a.builtin_double_consts;
#include "gm_builtin_consts.inc"
    for (const auto& kv : GM_BUILTIN_INT_CONSTS) c[kv.first] = kv.second;
    for (const auto& kv : GM_BUILTIN_DBL_CONSTS) dc[kv.first] = kv.second;
    c["true"] = 1; c["false"] = 0;
    c["self"] = -1; c["other"] = -2; c["all"] = -3; c["noone"] = -4; c["global"] = -5;
}

namespace {

// ============================================================
// Lexer
// ============================================================
enum class TokKind {
    Eof, Ident, Number, String, TemplateStr,
    // Keywords
    KwIf, KwThen, KwElse, KwFor, KwWhile, KwDo, KwUntil, KwRepeat,
    KwSwitch, KwCase, KwDefault, KwBreak, KwContinue, KwReturn, KwExit,
    KwVar, KwGlobalvar, KwStatic, KwFunction, KwConstructor, KwNew,
    KwWith, KwTry, KwCatch, KwFinally, KwThrow, KwEnum,
    KwDiv, KwMod, KwAnd, KwOr, KwXor, KwNot,
    KwTrue, KwFalse, KwUndefined,
    // Punctuation & operators
    LParen, RParen, LBrace, RBrace, LBracket, RBracket,
    LBrackStruct, LBrackMap, LBrackList, LBrackGrid, LBrackArr, // [$ [? [| [# [@
    Comma, Semicolon, Colon, Dot, Question,
    Plus, Minus, Star, Slash, Percent,
    Amp, Pipe, Caret, Tilde, Bang,
    Shl, Shr,
    Eq, Neq, Lt, Lte, Gt, Gte,
    AndAnd, OrOr, XorXor, NullCoal,
    Assign, PlusEq, MinusEq, StarEq, SlashEq, PercentEq,
    AmpEq, PipeEq, CaretEq, NullCoalEq,
    PlusPlus, MinusMinus
};

struct Token {
    TokKind kind = TokKind::Eof;
    std::string text;
    double num = 0.0;
    bool is_int = false;
    int64_t ival = 0;
    int line = 1;
};

struct Lexer {
    const std::string& s;
    size_t pos = 0;
    int line = 1;
    std::string err;
    std::unordered_map<std::string, std::string> macros;

    char peek(size_t off = 0) const {
        return (pos + off < s.size()) ? s[pos + off] : '\0';
    }
    char get() {
        if (pos >= s.size()) return '\0';
        char c = s[pos++];
        if (c == '\n') line++;
        return c;
    }

    void skip_ws_and_comments() {
        while (pos < s.size()) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                get();
            } else if (c == '/' && peek(1) == '/') {
                while (pos < s.size() && peek() != '\n') get();
            } else if (c == '/' && peek(1) == '*') {
                get(); get();
                while (pos < s.size() && !(peek() == '*' && peek(1) == '/')) get();
                if (pos < s.size()) { get(); get(); }
            } else if (c == '#' && s.compare(pos, 6, "#macro") == 0 &&
                       (pos + 6 >= s.size() || !std::isalnum((unsigned char)s[pos + 6]))) {
                for (int k = 0; k < 6; ++k) get();
                while (pos < s.size() && (peek() == ' ' || peek() == '\t')) get();
                std::string mname;
                while (pos < s.size() && (std::isalnum((unsigned char)peek()) || peek() == '_')) mname.push_back(get());
                while (pos < s.size() && (peek() == ' ' || peek() == '\t')) get();
                std::string mbody;
                while (pos < s.size() && peek() != '\n') {
                    if (peek() == '/' && peek(1) == '/') {
                        while (pos < s.size() && peek() != '\n') get();
                        break;
                    }
                    char mc = get();
                    if (mc != '\r') mbody.push_back(mc);
                }
                while (!mbody.empty() && (mbody.back() == ' ' || mbody.back() == '\t')) mbody.pop_back();
                if (!mname.empty() && !mbody.empty()) macros[mname] = mbody;
            } else if (c == '#' && (s.compare(pos, 7, "#region") == 0 ||
                                    s.compare(pos, 10, "#endregion") == 0)) {
                while (pos < s.size() && peek() != '\n') get();
            } else {
                break;
            }
        }
    }

    bool read_string(char quote, bool verbatim, std::string& out) {
        out.clear();
        while (pos < s.size()) {
            char c = get();
            if (c == quote) return true;
            if (!verbatim && c == '\\') {
                if (pos >= s.size()) { err = "Unterminated escape"; return false; }
                char e = get();
                switch (e) {
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case '\\': out.push_back('\\'); break;
                    case '"': out.push_back('"'); break;
                    case '\'': out.push_back('\''); break;
                    case '0': out.push_back('\0'); break;
                    case 'x': {
                        int v = 0;
                        for (int k = 0; k < 2 && std::isxdigit((unsigned char)peek()); ++k) {
                            char h = get();
                            v = (v << 4) | (h <= '9' ? h - '0' : (std::tolower((unsigned char)h) - 'a' + 10));
                        }
                        out.push_back((char)v);
                        break;
                    }
                    case 'u': {
                        uint32_t cp = 0;
                        int digits = 0;
                        for (int k = 0; k < 4 && std::isxdigit((unsigned char)peek()); ++k) {
                            char h = get();
                            cp = (cp << 4) | (uint32_t)(h <= '9' ? h - '0' : (std::tolower((unsigned char)h) - 'a' + 10));
                            digits++;
                        }
                        if (digits == 0) { out.push_back('u'); break; }
                        if (cp <= 0x7Fu) {
                            out.push_back((char)cp);
                        } else if (cp <= 0x7FFu) {
                            out.push_back((char)(0xC0u | (cp >> 6)));
                            out.push_back((char)(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back((char)(0xE0u | (cp >> 12)));
                            out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back((char)(0x80u | (cp & 0x3Fu)));
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated string literal";
        return false;
    }

    bool lex_all(std::vector<Token>& out) {
        static const std::unordered_map<std::string, TokKind> KWS = {
            {"if", TokKind::KwIf}, {"then", TokKind::KwThen}, {"else", TokKind::KwElse},
            {"for", TokKind::KwFor}, {"while", TokKind::KwWhile}, {"do", TokKind::KwDo},
            {"until", TokKind::KwUntil}, {"repeat", TokKind::KwRepeat},
            {"switch", TokKind::KwSwitch}, {"case", TokKind::KwCase}, {"default", TokKind::KwDefault},
            {"break", TokKind::KwBreak}, {"continue", TokKind::KwContinue},
            {"return", TokKind::KwReturn}, {"exit", TokKind::KwExit},
            {"var", TokKind::KwVar}, {"globalvar", TokKind::KwGlobalvar}, {"static", TokKind::KwStatic},
            {"function", TokKind::KwFunction}, {"constructor", TokKind::KwConstructor}, {"new", TokKind::KwNew},
            {"with", TokKind::KwWith}, {"try", TokKind::KwTry}, {"catch", TokKind::KwCatch},
            {"finally", TokKind::KwFinally}, {"throw", TokKind::KwThrow}, {"enum", TokKind::KwEnum},
            {"div", TokKind::KwDiv}, {"mod", TokKind::KwMod},
            {"and", TokKind::KwAnd}, {"or", TokKind::KwOr}, {"xor", TokKind::KwXor}, {"not", TokKind::KwNot},
            {"true", TokKind::KwTrue}, {"false", TokKind::KwFalse}, {"undefined", TokKind::KwUndefined},
        };

        while (true) {
            skip_ws_and_comments();
            Token t;
            t.line = line;
            if (pos >= s.size()) {
                t.kind = TokKind::Eof;
                out.push_back(t);
                return true;
            }
            char c = peek();

            // Template string $"..."
            if (c == '$' && peek(1) == '"') {
                get(); get();
                t.kind = TokKind::TemplateStr;
                // Preserve raw template interior until unescaped closing quote (handling nested { "..." })
                int brace_depth = 0;
                bool in_inner_str = false;
                while (pos < s.size()) {
                    char ch = get();
                    if (brace_depth == 0 && ch == '"') break;
                    if (ch == '\\' && pos < s.size()) {
                        t.text.push_back(ch);
                        t.text.push_back(get());
                        continue;
                    }
                    if (brace_depth > 0 && ch == '"') in_inner_str = !in_inner_str;
                    else if (!in_inner_str && ch == '{') brace_depth++;
                    else if (!in_inner_str && ch == '}' && brace_depth > 0) brace_depth--;
                    t.text.push_back(ch);
                }
                out.push_back(std::move(t));
                continue;
            }

            // VM intrinsic identifiers @@Name@@ (e.g. @@string@@, @@This@@, @@NewGMLObject@@)
            if (c == '@' && peek(1) == '@' && (std::isalpha((unsigned char)peek(2)) || peek(2) == '_')) {
                size_t scan = 2;
                while (std::isalnum((unsigned char)peek(scan)) || peek(scan) == '_') scan++;
                if (peek(scan) == '@' && peek(scan + 1) == '@') {
                    for (size_t k = 0; k < scan + 2; ++k) t.text.push_back(get());
                    t.kind = TokKind::Ident;
                    out.push_back(std::move(t));
                    continue;
                }
            }

            // Verbatim string @"..." or @'...'
            if (c == '@' && (peek(1) == '"' || peek(1) == '\'')) {
                get();
                char q = get();
                t.kind = TokKind::String;
                if (!read_string(q, true, t.text)) return false;
                out.push_back(std::move(t));
                continue;
            }

            // Regular string "..." or '...'
            if (c == '"' || c == '\'') {
                char q = get();
                t.kind = TokKind::String;
                if (!read_string(q, false, t.text)) return false;
                out.push_back(std::move(t));
                continue;
            }

            // Hex literal $FF... or #RRGGBB color literal
            if ((c == '$' || c == '#') && std::isxdigit((unsigned char)peek(1))) {
                bool is_css_color = (c == '#');
                get();
                std::string hx;
                while (std::isxdigit((unsigned char)peek())) hx.push_back(get());
                int64_t val = (int64_t)std::strtoull(hx.c_str(), nullptr, 16);
                if (is_css_color && hx.size() == 6) {
                    // GML #RRGGBB -> 0xBBGGRR
                    int64_t r = (val >> 16) & 0xFF, g = (val >> 8) & 0xFF, b = val & 0xFF;
                    val = (b << 16) | (g << 8) | r;
                }
                t.kind = TokKind::Number;
                t.is_int = true;
                t.ival = val;
                t.num = (double)val;
                out.push_back(std::move(t));
                continue;
            }

            // Numbers
            if (std::isdigit((unsigned char)c) || (c == '.' && std::isdigit((unsigned char)peek(1)))) {
                std::string ns;
                if (c == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
                    get(); get();
                    while (std::isxdigit((unsigned char)peek()) || peek() == '_') {
                        char hc = get();
                        if (hc != '_') ns.push_back(hc);
                    }
                    t.kind = TokKind::Number;
                    t.is_int = true;
                    t.ival = (int64_t)std::strtoull(ns.c_str(), nullptr, 16);
                    t.num = (double)t.ival;
                    out.push_back(std::move(t));
                    continue;
                }
                bool is_float = false;
                while (std::isdigit((unsigned char)peek()) || peek() == '_') {
                    char dc = get();
                    if (dc != '_') ns.push_back(dc);
                }
                if (peek() == '.' && std::isdigit((unsigned char)peek(1))) {
                    is_float = true;
                    ns.push_back(get());
                    while (std::isdigit((unsigned char)peek()) || peek() == '_') {
                        char dc = get();
                        if (dc != '_') ns.push_back(dc);
                    }
                }
                if (peek() == 'e' || peek() == 'E') {
                    is_float = true;
                    ns.push_back(get());
                    if (peek() == '+' || peek() == '-') ns.push_back(get());
                    while (std::isdigit((unsigned char)peek())) ns.push_back(get());
                }
                t.kind = TokKind::Number;
                t.is_int = !is_float;
                t.num = std::strtod(ns.c_str(), nullptr);
                t.ival = is_float ? (int64_t)t.num : std::strtoll(ns.c_str(), nullptr, 10);
                out.push_back(std::move(t));
                continue;
            }

            // Identifiers & keywords (with single-level #macro expansion)
            if (std::isalpha((unsigned char)c) || c == '_') {
                while (std::isalnum((unsigned char)peek()) || peek() == '_') t.text.push_back(get());
                auto mit = macros.find(t.text);
                if (mit != macros.end() && (out.empty() || out.back().kind != TokKind::Dot)) {
                    std::vector<Token> mtoks;
                    Lexer mlex{mit->second, 0, t.line, "", {}};
                    if (mlex.lex_all(mtoks)) {
                        for (auto& mt : mtoks) {
                            if (mt.kind != TokKind::Eof) {
                                mt.line = t.line;
                                out.push_back(std::move(mt));
                            }
                        }
                        continue;
                    }
                }
                auto kit = KWS.find(t.text);
                t.kind = (kit != KWS.end()) ? kit->second : TokKind::Ident;
                out.push_back(std::move(t));
                continue;
            }

            // Multi-char operators & accessors
            char c2 = peek(1);
            char c3 = peek(2);
            auto can_index_prev = [&]() {
                if (out.empty()) return false;
                TokKind pk = out.back().kind;
                return pk == TokKind::Ident || pk == TokKind::RParen || pk == TokKind::RBracket;
            };
            if (c == '?' && c2 == '?' && c3 == '=') { get(); get(); get(); t.kind = TokKind::NullCoalEq; out.push_back(t); continue; }
            if (c == '[' && c2 == '$' && (c3 != '"' || can_index_prev())) { get(); get(); t.kind = TokKind::LBrackStruct; out.push_back(t); continue; }
            if (c == '[' && c2 == '?') { get(); get(); t.kind = TokKind::LBrackMap; out.push_back(t); continue; }
            if (c == '[' && c2 == '|') { get(); get(); t.kind = TokKind::LBrackList; out.push_back(t); continue; }
            if (c == '[' && c2 == '#') { get(); get(); t.kind = TokKind::LBrackGrid; out.push_back(t); continue; }
            if (c == '[' && c2 == '@') { get(); get(); t.kind = TokKind::LBrackArr; out.push_back(t); continue; }
            if (c == '=' && c2 == '=') { get(); get(); t.kind = TokKind::Eq; out.push_back(t); continue; }
            if (c == '!' && c2 == '=') { get(); get(); t.kind = TokKind::Neq; out.push_back(t); continue; }
            if (c == '<' && c2 == '>') { get(); get(); t.kind = TokKind::Neq; out.push_back(t); continue; }
            if (c == '<' && c2 == '=') { get(); get(); t.kind = TokKind::Lte; out.push_back(t); continue; }
            if (c == '>' && c2 == '=') { get(); get(); t.kind = TokKind::Gte; out.push_back(t); continue; }
            if (c == '<' && c2 == '<') { get(); get(); t.kind = TokKind::Shl; out.push_back(t); continue; }
            if (c == '>' && c2 == '>') { get(); get(); t.kind = TokKind::Shr; out.push_back(t); continue; }
            if (c == '&' && c2 == '&') { get(); get(); t.kind = TokKind::AndAnd; out.push_back(t); continue; }
            if (c == '|' && c2 == '|') { get(); get(); t.kind = TokKind::OrOr; out.push_back(t); continue; }
            if (c == '^' && c2 == '^') { get(); get(); t.kind = TokKind::XorXor; out.push_back(t); continue; }
            if (c == '?' && c2 == '?') { get(); get(); t.kind = TokKind::NullCoal; out.push_back(t); continue; }
            if (c == '+' && c2 == '+') { get(); get(); t.kind = TokKind::PlusPlus; out.push_back(t); continue; }
            if (c == '-' && c2 == '-') { get(); get(); t.kind = TokKind::MinusMinus; out.push_back(t); continue; }
            if (c == '+' && c2 == '=') { get(); get(); t.kind = TokKind::PlusEq; out.push_back(t); continue; }
            if (c == '-' && c2 == '=') { get(); get(); t.kind = TokKind::MinusEq; out.push_back(t); continue; }
            if (c == '*' && c2 == '=') { get(); get(); t.kind = TokKind::StarEq; out.push_back(t); continue; }
            if (c == '/' && c2 == '=') { get(); get(); t.kind = TokKind::SlashEq; out.push_back(t); continue; }
            if (c == '%' && c2 == '=') { get(); get(); t.kind = TokKind::PercentEq; out.push_back(t); continue; }
            if (c == '&' && c2 == '=') { get(); get(); t.kind = TokKind::AmpEq; out.push_back(t); continue; }
            if (c == '|' && c2 == '=') { get(); get(); t.kind = TokKind::PipeEq; out.push_back(t); continue; }
            if (c == '^' && c2 == '=') { get(); get(); t.kind = TokKind::CaretEq; out.push_back(t); continue; }
            if (c == ':' && c2 == '=') { get(); get(); t.kind = TokKind::Assign; out.push_back(t); continue; }

            get();
            switch (c) {
                case '(': t.kind = TokKind::LParen; break;
                case ')': t.kind = TokKind::RParen; break;
                case '{': t.kind = TokKind::LBrace; break;
                case '}': t.kind = TokKind::RBrace; break;
                case '[': t.kind = TokKind::LBracket; break;
                case ']': t.kind = TokKind::RBracket; break;
                case ',': t.kind = TokKind::Comma; break;
                case ';': t.kind = TokKind::Semicolon; break;
                case ':': t.kind = TokKind::Colon; break;
                case '.': t.kind = TokKind::Dot; break;
                case '?': t.kind = TokKind::Question; break;
                case '+': t.kind = TokKind::Plus; break;
                case '-': t.kind = TokKind::Minus; break;
                case '*': t.kind = TokKind::Star; break;
                case '/': t.kind = TokKind::Slash; break;
                case '%': t.kind = TokKind::Percent; break;
                case '&': t.kind = TokKind::Amp; break;
                case '|': t.kind = TokKind::Pipe; break;
                case '^': t.kind = TokKind::Caret; break;
                case '~': t.kind = TokKind::Tilde; break;
                case '!': t.kind = TokKind::Bang; break;
                case '<': t.kind = TokKind::Lt; break;
                case '>': t.kind = TokKind::Gt; break;
                case '=': t.kind = TokKind::Assign; break;
                default:
                    err = "Unexpected character '" + std::string(1, c) + "' at line " + std::to_string(line);
                    return false;
            }
            out.push_back(t);
        }
    }
};

// ============================================================
// AST Nodes
// ============================================================
struct Stmt;
struct Expr;
using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;

enum class AccKind { Array, Struct, Map, List, Grid };

struct ParamSpec {
    std::string name;
    ExprPtr default_val;
};

struct Expr {
    enum class Kind {
        Num, Bool, Undefined, Str, Ident,
        ArrayLit, StructLit,
        Unary, Binary, Ternary, NullCoal,
        Member, Index, Call, NewExpr,
        Assign, Update, FuncLit
    };
    Kind kind;
    int line = 1;
    // payloads
    double dval = 0.0;
    int64_t ival = 0;
    bool is_int = false;
    bool bval = false;
    std::string sval;
    TokKind op = TokKind::Eof;
    AccKind acc = AccKind::Array;
    bool prefix = false;
    ExprPtr lhs, rhs, cond;
    std::vector<ExprPtr> args;
    std::vector<std::pair<std::string, ExprPtr>> kv_pairs;
    // FuncLit
    std::string fn_name;
    std::vector<ParamSpec> params;
    std::vector<StmtPtr> body;
    bool is_constructor = false;
    std::string parent_ctor;
    std::vector<ExprPtr> parent_args;

    explicit Expr(Kind k, int l = 1) : kind(k), line(l) {}
};

struct SwitchCase {
    ExprPtr label; // nullptr for default
    std::vector<StmtPtr> stmts;
};

struct Stmt {
    enum class Kind {
        Block, VarDecl, StaticDecl, ExprStmt, If, While, DoUntil, Repeat, For,
        Switch, With, Try, Return, Exit, Break, Continue, Throw, FuncDecl, Empty
    };
    Kind kind;
    int line = 1;
    std::vector<StmtPtr> stmts;
    std::vector<std::pair<std::string, ExprPtr>> decls;
    ExprPtr expr, cond, step;
    StmtPtr init_stmt, then_stmt, else_stmt, body_stmt;
    std::vector<SwitchCase> cases;
    std::string catch_var;
    StmtPtr catch_stmt, finally_stmt;
    // FuncDecl
    std::string fn_name;
    std::vector<ParamSpec> params;
    std::vector<StmtPtr> fn_body;
    bool is_constructor = false;
    std::string parent_ctor;
    std::vector<ExprPtr> parent_args;

    explicit Stmt(Kind k, int l = 1) : kind(k), line(l) {}
};

// ============================================================
// Recursive Descent Parser
// ============================================================
struct Parser {
    const std::vector<Token>& toks;
    size_t pos = 0;
    std::string err;
    std::unordered_map<std::string, std::unordered_map<std::string, int64_t>> enums;
    std::unordered_set<std::string> globalvars;

    const Token& peek(size_t off = 0) const {
        return (pos + off < toks.size()) ? toks[pos + off] : toks.back();
    }
    const Token& get() { return toks[pos < toks.size() ? pos++ : toks.size() - 1]; }
    bool match(TokKind k) {
        if (peek().kind == k) { get(); return true; }
        return false;
    }
    bool expect(TokKind k, const char* msg) {
        if (peek().kind == k) { get(); return true; }
        err = std::string(msg) + " at line " + std::to_string(peek().line);
        return false;
    }

    bool parse_program(std::vector<StmtPtr>& out) {
        while (peek().kind != TokKind::Eof) {
            if (match(TokKind::Semicolon)) continue;
            if (peek().kind == TokKind::KwEnum) {
                if (!parse_enum()) return false;
                continue;
            }
            if (peek().kind == TokKind::KwGlobalvar) {
                get();
                while (peek().kind == TokKind::Ident) {
                    globalvars.insert(get().text);
                    if (!match(TokKind::Comma)) break;
                }
                match(TokKind::Semicolon);
                continue;
            }
            auto st = parse_stmt();
            if (!st) return false;
            out.push_back(std::move(st));
        }
        return true;
    }

    bool parse_enum() {
        get(); // enum
        if (peek().kind != TokKind::Ident) { err = "Expected enum name"; return false; }
        std::string ename = get().text;
        if (!expect(TokKind::LBrace, "Expected '{' after enum name")) return false;
        int64_t next_v = 0;
        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            if (peek().kind != TokKind::Ident) { err = "Expected enum member"; return false; }
            std::string mname = get().text;
            if (match(TokKind::Assign)) {
                bool neg = match(TokKind::Minus);
                if (peek().kind != TokKind::Number) { err = "Expected constant in enum"; return false; }
                next_v = get().ival * (neg ? -1 : 1);
            }
            enums[ename][mname] = next_v++;
            if (!match(TokKind::Comma)) break;
        }
        if (!expect(TokKind::RBrace, "Expected '}' at end of enum")) return false;
        match(TokKind::Semicolon);
        return true;
    }

    bool parse_params(std::vector<ParamSpec>& params) {
        if (!expect(TokKind::LParen, "Expected '('")) return false;
        while (peek().kind != TokKind::RParen && peek().kind != TokKind::Eof) {
            if (peek().kind != TokKind::Ident) { err = "Expected parameter name at line " + std::to_string(peek().line); return false; }
            ParamSpec ps;
            ps.name = get().text;
            if (match(TokKind::Assign)) {
                ps.default_val = parse_expr();
                if (!ps.default_val) return false;
            }
            params.push_back(std::move(ps));
            if (!match(TokKind::Comma)) break;
        }
        return expect(TokKind::RParen, "Expected ')'");
    }

    bool parse_func_body(std::vector<StmtPtr>& body, bool& is_ctor,
                         std::string& parent_ctor, std::vector<ExprPtr>& parent_args) {
        if (match(TokKind::Colon)) {
            // Parent constructor call `: Base(a, b)`
            if (peek().kind == TokKind::Ident) {
                parent_ctor = get().text;
                if (match(TokKind::LParen)) {
                    while (peek().kind != TokKind::RParen && peek().kind != TokKind::Eof) {
                        auto a = parse_expr();
                        if (!a) return false;
                        parent_args.push_back(std::move(a));
                        if (!match(TokKind::Comma)) break;
                    }
                    if (!expect(TokKind::RParen, "Expected ')' after parent constructor args")) return false;
                }
            }
        }
        if (match(TokKind::KwConstructor)) is_ctor = true;
        if (!expect(TokKind::LBrace, "Expected '{' for function body")) return false;
        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            if (match(TokKind::Semicolon)) continue;
            auto st = parse_stmt();
            if (!st) return false;
            body.push_back(std::move(st));
        }
        return expect(TokKind::RBrace, "Expected '}' at end of function");
    }

    StmtPtr parse_stmt() {
        int ln = peek().line;
        switch (peek().kind) {
            case TokKind::Semicolon:
                get();
                return std::make_unique<Stmt>(Stmt::Kind::Empty, ln);

            case TokKind::LBrace: {
                get();
                auto blk = std::make_unique<Stmt>(Stmt::Kind::Block, ln);
                while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
                    if (match(TokKind::Semicolon)) continue;
                    auto s = parse_stmt();
                    if (!s) return nullptr;
                    blk->stmts.push_back(std::move(s));
                }
                if (!expect(TokKind::RBrace, "Expected '}'")) return nullptr;
                return blk;
            }

            case TokKind::KwVar:
            case TokKind::KwStatic: {
                bool is_st = (get().kind == TokKind::KwStatic);
                auto vd = std::make_unique<Stmt>(is_st ? Stmt::Kind::StaticDecl : Stmt::Kind::VarDecl, ln);
                if (is_st && peek().kind == TokKind::KwFunction) {
                    get();
                    if (peek().kind != TokKind::Ident) { err = "Expected function name after static function at line " + std::to_string(peek().line); return nullptr; }
                    std::string fn_nm = get().text;
                    auto fn = std::make_unique<Expr>(Expr::Kind::FuncLit, ln);
                    fn->fn_name = fn_nm;
                    if (!parse_params(fn->params)) return nullptr;
                    if (!parse_func_body(fn->body, fn->is_constructor, fn->parent_ctor, fn->parent_args)) return nullptr;
                    match(TokKind::Semicolon);
                    vd->decls.push_back({fn_nm, std::move(fn)});
                    return vd;
                }
                do {
                    if (peek().kind != TokKind::Ident) { err = "Expected variable name at line " + std::to_string(peek().line); return nullptr; }
                    std::string vn = get().text;
                    ExprPtr init;
                    if (match(TokKind::Assign)) {
                        init = parse_expr();
                        if (!init) return nullptr;
                    }
                    vd->decls.push_back({vn, std::move(init)});
                } while (match(TokKind::Comma));
                match(TokKind::Semicolon);
                return vd;
            }

            case TokKind::KwFunction: {
                // Named function declaration: function foo(...) { ... }
                if (peek(1).kind == TokKind::Ident) {
                    get();
                    auto fd = std::make_unique<Stmt>(Stmt::Kind::FuncDecl, ln);
                    fd->fn_name = get().text;
                    if (!parse_params(fd->params)) return nullptr;
                    if (!parse_func_body(fd->fn_body, fd->is_constructor, fd->parent_ctor, fd->parent_args)) return nullptr;
                    match(TokKind::Semicolon);
                    return fd;
                }
                break; // fall through to expression statement
            }

            case TokKind::KwIf: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::If, ln);
                st->cond = parse_expr();
                if (!st->cond) return nullptr;
                match(TokKind::KwThen);
                st->then_stmt = parse_stmt();
                if (!st->then_stmt) return nullptr;
                if (match(TokKind::KwElse)) {
                    st->else_stmt = parse_stmt();
                    if (!st->else_stmt) return nullptr;
                }
                return st;
            }

            case TokKind::KwWhile: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::While, ln);
                st->cond = parse_expr();
                if (!st->cond) return nullptr;
                match(TokKind::KwDo);
                st->body_stmt = parse_stmt();
                return st->body_stmt ? std::move(st) : nullptr;
            }

            case TokKind::KwDo: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::DoUntil, ln);
                st->body_stmt = parse_stmt();
                if (!st->body_stmt) return nullptr;
                if (!expect(TokKind::KwUntil, "Expected 'until' after do")) return nullptr;
                st->cond = parse_expr();
                if (!st->cond) return nullptr;
                match(TokKind::Semicolon);
                return st;
            }

            case TokKind::KwRepeat: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::Repeat, ln);
                st->cond = parse_expr();
                if (!st->cond) return nullptr;
                st->body_stmt = parse_stmt();
                return st->body_stmt ? std::move(st) : nullptr;
            }

            case TokKind::KwFor: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::For, ln);
                if (!expect(TokKind::LParen, "Expected '(' after for")) return nullptr;
                if (peek().kind != TokKind::Semicolon) {
                    st->init_stmt = parse_stmt();
                    if (!st->init_stmt) return nullptr;
                } else {
                    get();
                }
                if (peek().kind != TokKind::Semicolon) {
                    st->cond = parse_expr();
                    if (!st->cond) return nullptr;
                }
                if (!expect(TokKind::Semicolon, "Expected ';' in for")) return nullptr;
                if (peek().kind != TokKind::RParen) {
                    st->step = parse_expr();
                    if (!st->step) return nullptr;
                    while (match(TokKind::Comma)) {
                        // Support comma-separated for-step expressions by chaining in a dummy Binary(Comma)
                        auto next_step = parse_expr();
                        if (!next_step) return nullptr;
                        auto seq = std::make_unique<Expr>(Expr::Kind::Binary, ln);
                        seq->op = TokKind::Comma;
                        seq->lhs = std::move(st->step);
                        seq->rhs = std::move(next_step);
                        st->step = std::move(seq);
                    }
                    match(TokKind::Semicolon);
                }
                if (!expect(TokKind::RParen, "Expected ')' in for")) return nullptr;
                st->body_stmt = parse_stmt();
                return st->body_stmt ? std::move(st) : nullptr;
            }

            case TokKind::KwSwitch: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::Switch, ln);
                st->expr = parse_expr();
                if (!st->expr) return nullptr;
                if (!expect(TokKind::LBrace, "Expected '{' after switch")) return nullptr;
                while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
                    SwitchCase sc;
                    if (match(TokKind::KwCase)) {
                        sc.label = parse_expr();
                        if (!sc.label) return nullptr;
                        if (!expect(TokKind::Colon, "Expected ':' after case")) return nullptr;
                    } else if (match(TokKind::KwDefault)) {
                        if (!expect(TokKind::Colon, "Expected ':' after default")) return nullptr;
                    } else {
                        err = "Expected 'case' or 'default' in switch at line " + std::to_string(peek().line);
                        return nullptr;
                    }
                    while (peek().kind != TokKind::KwCase && peek().kind != TokKind::KwDefault &&
                           peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
                        if (match(TokKind::Semicolon)) continue;
                        auto cs = parse_stmt();
                        if (!cs) return nullptr;
                        sc.stmts.push_back(std::move(cs));
                    }
                    st->cases.push_back(std::move(sc));
                }
                if (!expect(TokKind::RBrace, "Expected '}' after switch")) return nullptr;
                return st;
            }

            case TokKind::KwWith: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::With, ln);
                st->expr = parse_expr();
                if (!st->expr) return nullptr;
                match(TokKind::KwDo);
                st->body_stmt = parse_stmt();
                return st->body_stmt ? std::move(st) : nullptr;
            }

            case TokKind::KwTry: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::Try, ln);
                st->body_stmt = parse_stmt();
                if (!st->body_stmt) return nullptr;
                if (match(TokKind::KwCatch)) {
                    if (!expect(TokKind::LParen, "Expected '(' after catch")) return nullptr;
                    if (peek().kind != TokKind::Ident) { err = "Expected catch variable"; return nullptr; }
                    st->catch_var = get().text;
                    if (!expect(TokKind::RParen, "Expected ')' after catch var")) return nullptr;
                    st->catch_stmt = parse_stmt();
                    if (!st->catch_stmt) return nullptr;
                }
                if (match(TokKind::KwFinally)) {
                    st->finally_stmt = parse_stmt();
                    if (!st->finally_stmt) return nullptr;
                }
                return st;
            }

            case TokKind::KwReturn: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::Return, ln);
                bool starts_expr = can_start_expr(peek().kind) &&
                                   !(peek().line > ln && peek().kind == TokKind::Ident && is_assign_op(peek(1).kind));
                if (starts_expr) {
                    st->expr = parse_expr();
                    if (!st->expr) return nullptr;
                }
                match(TokKind::Semicolon);
                return st;
            }

            case TokKind::KwExit:
                get(); match(TokKind::Semicolon);
                return std::make_unique<Stmt>(Stmt::Kind::Exit, ln);

            case TokKind::KwBreak:
                get(); match(TokKind::Semicolon);
                return std::make_unique<Stmt>(Stmt::Kind::Break, ln);

            case TokKind::KwContinue:
                get(); match(TokKind::Semicolon);
                return std::make_unique<Stmt>(Stmt::Kind::Continue, ln);

            case TokKind::KwThrow: {
                get();
                auto st = std::make_unique<Stmt>(Stmt::Kind::Throw, ln);
                st->expr = parse_expr();
                if (!st->expr) return nullptr;
                match(TokKind::Semicolon);
                return st;
            }

            default:
                break;
        }

        // Expression statement (also handles assignment)
        auto ex = parse_expr();
        if (!ex) return nullptr;
        match(TokKind::Semicolon);
        auto st = std::make_unique<Stmt>(Stmt::Kind::ExprStmt, ln);
        st->expr = std::move(ex);
        return st;
    }

    static bool can_start_expr(TokKind k) {
        switch (k) {
            case TokKind::Ident: case TokKind::Number: case TokKind::String:
            case TokKind::TemplateStr: case TokKind::KwTrue: case TokKind::KwFalse:
            case TokKind::KwUndefined: case TokKind::KwNew: case TokKind::KwFunction:
            case TokKind::LParen: case TokKind::LBracket: case TokKind::LBrace:
            case TokKind::Plus: case TokKind::Minus: case TokKind::Bang:
            case TokKind::KwNot: case TokKind::Tilde: case TokKind::PlusPlus:
            case TokKind::MinusMinus:
                return true;
            default: return false;
        }
    }

    static bool is_assign_op(TokKind k) {
        switch (k) {
            case TokKind::Assign: case TokKind::PlusEq: case TokKind::MinusEq:
            case TokKind::StarEq: case TokKind::SlashEq: case TokKind::PercentEq:
            case TokKind::AmpEq: case TokKind::PipeEq: case TokKind::CaretEq:
            case TokKind::NullCoalEq:
                return true;
            default: return false;
        }
    }

    ExprPtr parse_expr() { return parse_assign(); }

    ExprPtr parse_assign() {
        auto lhs = parse_ternary();
        if (!lhs) return nullptr;
        if (is_assign_op(peek().kind)) {
            TokKind op = get().kind;
            auto rhs = parse_assign();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Assign, lhs->line);
            e->op = op;
            e->lhs = std::move(lhs);
            e->rhs = std::move(rhs);
            return e;
        }
        return lhs;
    }

    ExprPtr parse_ternary() {
        auto c = parse_nullcoal();
        if (!c) return nullptr;
        if (match(TokKind::Question)) {
            auto t = parse_expr();
            if (!t) return nullptr;
            if (!expect(TokKind::Colon, "Expected ':' in ternary")) return nullptr;
            auto f = parse_ternary();
            if (!f) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Ternary, c->line);
            e->cond = std::move(c);
            e->lhs = std::move(t);
            e->rhs = std::move(f);
            return e;
        }
        return c;
    }

    ExprPtr parse_nullcoal() {
        auto lhs = parse_or();
        if (!lhs) return nullptr;
        while (match(TokKind::NullCoal)) {
            auto rhs = parse_or();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::NullCoal, lhs->line);
            e->lhs = std::move(lhs);
            e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_or() {
        auto lhs = parse_xor_log();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::OrOr || peek().kind == TokKind::KwOr) {
            get();
            auto rhs = parse_xor_log();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::OrOr;
            e->lhs = std::move(lhs);
            e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_xor_log() {
        auto lhs = parse_and();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::XorXor || peek().kind == TokKind::KwXor) {
            get();
            auto rhs = parse_and();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::XorXor;
            e->lhs = std::move(lhs);
            e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_and() {
        auto lhs = parse_bitor();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::AndAnd || peek().kind == TokKind::KwAnd) {
            get();
            auto rhs = parse_bitor();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::AndAnd;
            e->lhs = std::move(lhs);
            e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_bitor() {
        auto lhs = parse_bitxor();
        if (!lhs) return nullptr;
        while (match(TokKind::Pipe)) {
            auto rhs = parse_bitxor();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::Pipe; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_bitxor() {
        auto lhs = parse_bitand();
        if (!lhs) return nullptr;
        while (match(TokKind::Caret)) {
            auto rhs = parse_bitand();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::Caret; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_bitand() {
        auto lhs = parse_eq();
        if (!lhs) return nullptr;
        while (match(TokKind::Amp)) {
            auto rhs = parse_eq();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = TokKind::Amp; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_eq() {
        auto lhs = parse_rel();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::Eq || peek().kind == TokKind::Neq) {
            TokKind op = get().kind;
            auto rhs = parse_rel();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = op; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_rel() {
        auto lhs = parse_shift();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::Lt || peek().kind == TokKind::Lte ||
               peek().kind == TokKind::Gt || peek().kind == TokKind::Gte) {
            TokKind op = get().kind;
            auto rhs = parse_shift();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = op; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_shift() {
        auto lhs = parse_add();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::Shl || peek().kind == TokKind::Shr) {
            TokKind op = get().kind;
            auto rhs = parse_add();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = op; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_add() {
        auto lhs = parse_mul();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::Plus || peek().kind == TokKind::Minus) {
            TokKind op = get().kind;
            auto rhs = parse_mul();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = op; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_mul() {
        auto lhs = parse_unary();
        if (!lhs) return nullptr;
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Slash ||
               peek().kind == TokKind::Percent || peek().kind == TokKind::KwDiv ||
               peek().kind == TokKind::KwMod) {
            TokKind op = get().kind;
            auto rhs = parse_unary();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Binary, lhs->line);
            e->op = op; e->lhs = std::move(lhs); e->rhs = std::move(rhs);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr parse_unary() {
        int ln = peek().line;
        if (peek().kind == TokKind::Minus || peek().kind == TokKind::Plus ||
            peek().kind == TokKind::Bang || peek().kind == TokKind::KwNot ||
            peek().kind == TokKind::Tilde) {
            TokKind op = get().kind;
            if (op == TokKind::Plus) return parse_unary();
            auto rhs = parse_unary();
            if (!rhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Unary, ln);
            e->op = (op == TokKind::KwNot) ? TokKind::Bang : op;
            e->lhs = std::move(rhs);
            return e;
        }
        if (peek().kind == TokKind::PlusPlus || peek().kind == TokKind::MinusMinus) {
            TokKind op = get().kind;
            auto lhs = parse_postfix();
            if (!lhs) return nullptr;
            auto e = std::make_unique<Expr>(Expr::Kind::Update, ln);
            e->op = op; e->prefix = true; e->lhs = std::move(lhs);
            return e;
        }
        return parse_postfix();
    }

    ExprPtr parse_postfix() {
        auto lhs = parse_primary();
        if (!lhs) return nullptr;
        while (true) {
            if (match(TokKind::Dot)) {
                if (peek().kind != TokKind::Ident) { err = "Expected field name after '.' at line " + std::to_string(peek().line); return nullptr; }
                std::string field = get().text;
                // Resolve UnknownEnum.Value_N and user-defined enums at parse time!
                if (lhs->kind == Expr::Kind::Ident) {
                    if (lhs->sval == "UnknownEnum" && field.compare(0, 6, "Value_") == 0) {
                        auto num = std::make_unique<Expr>(Expr::Kind::Num, lhs->line);
                        num->is_int = true;
                        num->ival = std::strtoll(field.c_str() + 6, nullptr, 10);
                        num->dval = (double)num->ival;
                        lhs = std::move(num);
                        continue;
                    }
                    auto eit = enums.find(lhs->sval);
                    if (eit != enums.end()) {
                        auto mit = eit->second.find(field);
                        if (mit != eit->second.end()) {
                            auto num = std::make_unique<Expr>(Expr::Kind::Num, lhs->line);
                            num->is_int = true; num->ival = mit->second; num->dval = (double)mit->second;
                            lhs = std::move(num);
                            continue;
                        }
                    }
                }
                auto m = std::make_unique<Expr>(Expr::Kind::Member, lhs->line);
                m->lhs = std::move(lhs);
                m->sval = std::move(field);
                lhs = std::move(m);
            } else if (peek().kind == TokKind::LBracket || peek().kind == TokKind::LBrackStruct ||
                       peek().kind == TokKind::LBrackMap || peek().kind == TokKind::LBrackList ||
                       peek().kind == TokKind::LBrackGrid || peek().kind == TokKind::LBrackArr) {
                TokKind bk = get().kind;
                auto ix = std::make_unique<Expr>(Expr::Kind::Index, lhs->line);
                ix->lhs = std::move(lhs);
                ix->acc = (bk == TokKind::LBrackStruct) ? AccKind::Struct :
                          (bk == TokKind::LBrackMap)    ? AccKind::Map :
                          (bk == TokKind::LBrackList)   ? AccKind::List :
                          (bk == TokKind::LBrackGrid)   ? AccKind::Grid : AccKind::Array;
                do {
                    auto a = parse_expr();
                    if (!a) return nullptr;
                    ix->args.push_back(std::move(a));
                } while (match(TokKind::Comma));
                if (!expect(TokKind::RBracket, "Expected ']'")) return nullptr;
                lhs = std::move(ix);
            } else if (match(TokKind::LParen)) {
                auto call = std::make_unique<Expr>(Expr::Kind::Call, lhs->line);
                call->lhs = std::move(lhs);
                while (peek().kind != TokKind::RParen && peek().kind != TokKind::Eof) {
                    auto a = parse_expr();
                    if (!a) return nullptr;
                    call->args.push_back(std::move(a));
                    if (!match(TokKind::Comma)) break;
                }
                if (!expect(TokKind::RParen, "Expected ')' after call arguments")) return nullptr;
                lhs = std::move(call);
            } else if (peek().kind == TokKind::PlusPlus || peek().kind == TokKind::MinusMinus) {
                TokKind op = get().kind;
                auto u = std::make_unique<Expr>(Expr::Kind::Update, lhs->line);
                u->op = op; u->prefix = false; u->lhs = std::move(lhs);
                lhs = std::move(u);
            } else {
                break;
            }
        }
        return lhs;
    }

    ExprPtr parse_template_str(const std::string& raw, int ln) {
        // Desugar $"a {expr} b" into ("a " + string(expr) + " b")
        std::vector<ExprPtr> parts;
        std::string lit;
        auto flush_lit = [&]() {
            if (!lit.empty() || parts.empty()) {
                auto se = std::make_unique<Expr>(Expr::Kind::Str, ln);
                se->sval = std::move(lit);
                lit.clear();
                parts.push_back(std::move(se));
            }
        };
        for (size_t i = 0; i < raw.size(); ) {
            if (raw[i] == '\\' && i + 1 < raw.size()) {
                char e = raw[i + 1]; i += 2;
                switch (e) {
                    case 'n': lit.push_back('\n'); break;
                    case 'r': lit.push_back('\r'); break;
                    case 't': lit.push_back('\t'); break;
                    default: lit.push_back(e); break;
                }
            } else if (raw[i] == '{') {
                if (!lit.empty()) flush_lit();
                i++;
                int depth = 1;
                size_t start = i;
                bool in_q = false;
                while (i < raw.size() && depth > 0) {
                    if (raw[i] == '"' && (i == start || raw[i - 1] != '\\')) in_q = !in_q;
                    else if (!in_q && raw[i] == '{') depth++;
                    else if (!in_q && raw[i] == '}') depth--;
                    if (depth > 0) i++;
                }
                std::string expr_src = raw.substr(start, i - start);
                if (i < raw.size() && raw[i] == '}') i++;
                std::vector<Token> sub_toks;
                Lexer sub_lex{expr_src, 0, 1, "", {}};
                if (!sub_lex.lex_all(sub_toks)) { err = sub_lex.err; return nullptr; }
                Parser sub_p{sub_toks, 0, "", enums};
                auto sub_e = sub_p.parse_expr();
                if (!sub_e) { err = sub_p.err; return nullptr; }
                auto call = std::make_unique<Expr>(Expr::Kind::Call, ln);
                auto fn_id = std::make_unique<Expr>(Expr::Kind::Ident, ln);
                fn_id->sval = "string";
                call->lhs = std::move(fn_id);
                call->args.push_back(std::move(sub_e));
                parts.push_back(std::move(call));
            } else {
                lit.push_back(raw[i++]);
            }
        }
        if (!lit.empty() || parts.empty()) flush_lit();
        ExprPtr acc = std::move(parts[0]);
        for (size_t k = 1; k < parts.size(); ++k) {
            auto bin = std::make_unique<Expr>(Expr::Kind::Binary, ln);
            bin->op = TokKind::Plus;
            bin->lhs = std::move(acc);
            bin->rhs = std::move(parts[k]);
            acc = std::move(bin);
        }
        return acc;
    }

    ExprPtr parse_primary() {
        int ln = peek().line;
        switch (peek().kind) {
            case TokKind::Number: {
                Token t = get();
                auto e = std::make_unique<Expr>(Expr::Kind::Num, ln);
                e->is_int = t.is_int; e->ival = t.ival; e->dval = t.num;
                return e;
            }
            case TokKind::KwTrue:
            case TokKind::KwFalse: {
                bool bv = (get().kind == TokKind::KwTrue);
                auto e = std::make_unique<Expr>(Expr::Kind::Bool, ln);
                e->bval = bv;
                return e;
            }
            case TokKind::KwUndefined:
                get();
                return std::make_unique<Expr>(Expr::Kind::Undefined, ln);
            case TokKind::String: {
                auto e = std::make_unique<Expr>(Expr::Kind::Str, ln);
                e->sval = get().text;
                return e;
            }
            case TokKind::TemplateStr: {
                std::string raw = get().text;
                return parse_template_str(raw, ln);
            }
            case TokKind::Ident: {
                auto e = std::make_unique<Expr>(Expr::Kind::Ident, ln);
                e->sval = get().text;
                return e;
            }
            case TokKind::LParen: {
                get();
                auto e = parse_expr();
                if (!e) return nullptr;
                if (!expect(TokKind::RParen, "Expected ')'")) return nullptr;
                return e;
            }
            case TokKind::LBracket: {
                get();
                auto arr = std::make_unique<Expr>(Expr::Kind::ArrayLit, ln);
                while (peek().kind != TokKind::RBracket && peek().kind != TokKind::Eof) {
                    auto el = parse_expr();
                    if (!el) return nullptr;
                    arr->args.push_back(std::move(el));
                    if (!match(TokKind::Comma)) break;
                }
                if (!expect(TokKind::RBracket, "Expected ']' in array literal")) return nullptr;
                return arr;
            }
            case TokKind::LBrace: {
                get();
                auto st = std::make_unique<Expr>(Expr::Kind::StructLit, ln);
                while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
                    std::string k;
                    if (peek().kind == TokKind::Ident || peek().kind == TokKind::String) {
                        k = get().text;
                    } else {
                        err = "Expected struct key at line " + std::to_string(peek().line);
                        return nullptr;
                    }
                    if (!expect(TokKind::Colon, "Expected ':' in struct literal")) return nullptr;
                    auto v = parse_expr();
                    if (!v) return nullptr;
                    st->kv_pairs.push_back({k, std::move(v)});
                    if (!match(TokKind::Comma)) break;
                }
                if (!expect(TokKind::RBrace, "Expected '}' in struct literal")) return nullptr;
                return st;
            }
            case TokKind::KwNew: {
                get();
                auto callee = parse_primary();
                if (!callee) return nullptr;
                while (match(TokKind::Dot)) {
                    if (peek().kind != TokKind::Ident) { err = "Expected field name after '.' in new at line " + std::to_string(peek().line); return nullptr; }
                    auto m = std::make_unique<Expr>(Expr::Kind::Member, callee->line);
                    m->lhs = std::move(callee);
                    m->sval = get().text;
                    callee = std::move(m);
                }
                auto e = std::make_unique<Expr>(Expr::Kind::NewExpr, ln);
                e->lhs = std::move(callee);
                if (match(TokKind::LParen)) {
                    while (peek().kind != TokKind::RParen && peek().kind != TokKind::Eof) {
                        auto a = parse_expr();
                        if (!a) return nullptr;
                        e->args.push_back(std::move(a));
                        if (!match(TokKind::Comma)) break;
                    }
                    if (!expect(TokKind::RParen, "Expected ')' after new args")) return nullptr;
                }
                return e;
            }
            case TokKind::KwFunction: {
                get();
                auto fn = std::make_unique<Expr>(Expr::Kind::FuncLit, ln);
                if (peek().kind == TokKind::Ident) fn->fn_name = get().text;
                if (!parse_params(fn->params)) return nullptr;
                if (!parse_func_body(fn->body, fn->is_constructor, fn->parent_ctor, fn->parent_args)) return nullptr;
                return fn;
            }
            default:
                err = "Unexpected token at line " + std::to_string(ln);
                return nullptr;
        }
    }
};

// ============================================================
// GMVM17 Bytecode Emitter
// ============================================================
struct LoopCtx {
    std::vector<uint32_t> break_patches;
    std::vector<uint32_t> continue_patches;
    bool is_switch = false;
    bool is_with = false;
    int try_depth_at_entry = 0;
    int catch_depth_at_entry = 0;
    size_t finally_depth_at_entry = 0;
};

struct ScopeCtx {
    std::string script_prefix;
    std::unordered_map<std::string, uint16_t> locals;
    std::unordered_set<std::string> statics;
    std::unordered_map<std::string, int> param_indices; // param name -> argument index 0..N-1
    std::vector<LoopCtx> loops;
    std::vector<const Stmt*> active_finallies;
    int temp_counter = 0;
    int try_depth = 0;
    int catch_depth = 0;
    bool is_root_scope = false;
    bool has_static_init_block = false;

    std::string alloc_local(const std::string& name) {
        if (!locals.count(name)) {
            uint16_t idx = (uint16_t)locals.size();
            locals[name] = idx;
        }
        return name;
    }
    std::string alloc_temp() {
        return alloc_local("__vst_t" + std::to_string(temp_counter++));
    }
};

struct Emitter {
    const AssetLookup& assets;
    const CompileOptions& opts;
    CompiledBlob& out;
    std::string err;
    int anon_counter = 0;

    // Track locally declared functions and globalvars in this translation unit
    std::unordered_set<std::string> local_fn_names;
    std::unordered_set<std::string> globalvars;

    uint32_t cur_off() const { return (uint32_t)out.bytecode.size(); }

    void emit32(uint32_t w) {
        out.bytecode.push_back((uint8_t)(w & 0xFF));
        out.bytecode.push_back((uint8_t)((w >> 8) & 0xFF));
        out.bytecode.push_back((uint8_t)((w >> 16) & 0xFF));
        out.bytecode.push_back((uint8_t)((w >> 24) & 0xFF));
    }
    void emit64(uint64_t v) {
        emit32((uint32_t)(v & 0xFFFFFFFFu));
        emit32((uint32_t)((v >> 32) & 0xFFFFFFFFu));
    }
    void patch32_at(uint32_t off, uint32_t w) {
        out.bytecode[off]     = (uint8_t)(w & 0xFF);
        out.bytecode[off + 1] = (uint8_t)((w >> 8) & 0xFF);
        out.bytecode[off + 2] = (uint8_t)((w >> 16) & 0xFF);
        out.bytecode[off + 3] = (uint8_t)((w >> 24) & 0xFF);
    }

    static uint32_t make_op(GmOp op, GmType t1 = GmType::Double, GmType t2 = GmType::Double, uint16_t imm = 0) {
        return ((uint32_t)op << 24) | ((uint32_t)t2 << 20) | ((uint32_t)t1 << 16) | (uint32_t)imm;
    }

    uint32_t emit_branch(GmOp bop) {
        uint32_t at = cur_off();
        emit32((uint32_t)bop << 24);
        return at;
    }
    void patch_branch(uint32_t at, uint32_t target) {
        int32_t rel_words = ((int32_t)target - (int32_t)at) / 4;
        uint32_t cur = (uint32_t)out.bytecode[at] | ((uint32_t)out.bytecode[at+1]<<8) |
                       ((uint32_t)out.bytecode[at+2]<<16) | ((uint32_t)out.bytecode[at+3]<<24);
        uint32_t op_top = cur & 0xFF800000u;
        patch32_at(at, op_top | ((uint32_t)rel_words & 0x007FFFFFu));
    }

    void emit_conv(GmType from, GmType to) {
        if (from == to) return;
        emit32(make_op(GmOp::Conv, from, to));
    }

    void emit_push_i16_as_v(int16_t v) {
        emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)v));
        emit_conv(GmType::Int32, GmType::Var);
    }

    void emit_push_i32_as_v(int32_t v) {
        if (v >= -32768 && v <= 32767) {
            emit_push_i16_as_v((int16_t)v);
        } else {
            emit32(make_op(GmOp::Push, GmType::Int32, GmType::Double));
            emit32((uint32_t)v);
            emit_conv(GmType::Int32, GmType::Var);
        }
    }

    void emit_push_double_as_v(double d) {
        emit32(make_op(GmOp::Push, GmType::Double, GmType::Double));
        uint64_t bits = 0;
        std::memcpy(&bits, &d, 8);
        emit64(bits);
        emit_conv(GmType::Double, GmType::Var);
    }

    void emit_push_i64_as_v(int64_t v) {
        emit32(make_op(GmOp::Push, GmType::Int64, GmType::Double));
        emit64((uint64_t)v);
        emit_conv(GmType::Int64, GmType::Var);
    }

    void emit_push_bool_as_v(bool b) {
        emit32(make_op(GmOp::Push, GmType::Int16, GmType::Double, b ? 1 : 0));
        emit_conv(GmType::Bool, GmType::Var);
    }

    void emit_push_str_as_v(const std::string& sv) {
        emit32(make_op(GmOp::Push, GmType::String, GmType::Double));
        uint32_t op_off = cur_off();
        emit32(0); // patched with STRG index by form patcher
        out.str_refs.push_back({op_off, sv});
        emit_conv(GmType::String, GmType::Var);
    }

    void emit_push_asset_ref(uint8_t asset_type, uint32_t asset_id) {
        // Break.i pushref (0xFF02FFF5) + uint32((asset_type << 24) | asset_id)
        emit32(make_op(GmOp::Break, GmType::Int32, GmType::Double, 0xFFF5u));
        emit32(((uint32_t)asset_type << 24) | (asset_id & 0x00FFFFFFu));
    }

    void emit_push_func_ref(const std::string& fn_name) {
        emit32(make_op(GmOp::Push, GmType::Int32, GmType::Double));
        uint32_t op_off = cur_off();
        emit32(0);
        out.func_refs.push_back({op_off, fn_name, 0});
        emit_conv(GmType::Int32, GmType::Var);
    }

    void emit_call(const std::string& fn_name, uint16_t argc) {
        emit32(make_op(GmOp::Call, GmType::Int32, GmType::Double, argc));
        uint32_t op_off = cur_off();
        emit32(0);
        out.func_refs.push_back({op_off, fn_name, 0});
    }

    void emit_push_var(const std::string& name, int32_t inst, uint8_t top5 = 20) {
        GmOp op = GmOp::Push;
        if (inst == -7) op = GmOp::PushLoc;
        else if (inst == -5) op = GmOp::PushGlb;
        else if (inst == -6) op = GmOp::PushBltn;
        uint16_t imm = (uint16_t)(inst & 0xFFFF);
        uint32_t instr_off = cur_off();
        emit32(make_op(op, GmType::Var, GmType::Double, imm));
        emit32(0);
        out.var_refs.push_back({instr_off, name, inst == 0 ? -1 : inst, top5});
    }

    void emit_pop_var(const std::string& name, int32_t inst, uint8_t top5 = 20) {
        uint16_t imm = (uint16_t)(inst & 0xFFFF);
        uint32_t instr_off = cur_off();
        emit32(make_op(GmOp::Pop, GmType::Var, GmType::Var, imm));
        emit32(0);
        out.var_refs.push_back({instr_off, name, inst == 0 ? -1 : inst, top5});
    }

    void emit_pop_array(const std::string& name, int32_t vari_inst) {
        uint32_t instr_off = cur_off();
        emit32(make_op(GmOp::Pop, GmType::Var, GmType::Var, 0));
        emit32(0);
        out.var_refs.push_back({instr_off, name, vari_inst, 0}); // top5=0 => GMVM17 [array] auto-create store
    }

    void emit_push_array(const std::string& name, int32_t vari_inst) {
        uint32_t instr_off = cur_off();
        emit32(make_op(GmOp::Push, GmType::Var, GmType::Double, 0));
        emit32(0);
        out.var_refs.push_back({instr_off, name, vari_inst, 0}); // top5=0 => GMVM17 [array] load (e.g. view_camera[i])
    }

    void emit_popz() {
        emit32(make_op(GmOp::Popz, GmType::Var, GmType::Double));
    }

    // Resolve an unqualified identifier for reading (as .v on stack)
    bool emit_ident_read(const std::string& nm, ScopeCtx& sc) {
        // 0. Live scope references: self / other / global -> @@This@@ / @@Other@@ / @@Global@@
        if (nm == "self") { emit_call("@@This@@", 0); return true; }
        if (nm == "other") { emit_call("@@Other@@", 0); return true; }
        if (nm == "global") { emit_call("@@Global@@", 0); return true; }
        // 1. Function parameter alias -> argumentN (inst=-6 builtin)
        auto pit = sc.param_indices.find(nm);
        if (pit != sc.param_indices.end()) {
            emit_push_var("argument" + std::to_string(pit->second), -6, 20);
            return true;
        }
        // 2. Underanalyzer decompiled argument names `arg0..arg15` -> argument0..argument15
        if (nm.size() >= 4 && nm.compare(0, 3, "arg") == 0) {
            bool all_d = true;
            for (size_t k = 3; k < nm.size(); ++k) if (!std::isdigit((unsigned char)nm[k])) { all_d = false; break; }
            if (all_d && !sc.locals.count(nm) && !sc.statics.count(nm)) {
                emit_push_var("argument" + nm.substr(3), -6, 20);
                return true;
            }
        }
        // 3. Declared static var (inst = -16) or local var (inst = -7)
        if (sc.statics.count(nm)) {
            emit_push_var(nm, -16, 20);
            return true;
        }
        if (sc.locals.count(nm)) {
            emit_push_var(nm, -7, 20);
            return true;
        }
        if (globalvars.count(nm)) {
            emit_push_var(nm, -5, 20);
            return true;
        }
        // 4. Built-in numeric constants (double then int)
        auto dcit = assets.builtin_double_consts.find(nm);
        if (dcit != assets.builtin_double_consts.end()) {
            emit_push_double_as_v(dcit->second);
            return true;
        }
        auto cit = assets.builtin_consts.find(nm);
        if (cit != assets.builtin_consts.end()) {
            emit_push_i32_as_v((int32_t)cit->second);
            return true;
        }
        // 5. Built-in variables
        if (assets.builtin_vars.count(nm)) {
            emit_push_var(nm, -6, 20);
            return true;
        }
        // 6. Named assets (objects, sprites, sounds, rooms, fonts, shaders, scripts)
        if (auto it = assets.objects.find(nm); it != assets.objects.end()) { emit_push_asset_ref(0, it->second); return true; }
        if (auto it = assets.sprites.find(nm); it != assets.sprites.end()) { emit_push_asset_ref(1, it->second); return true; }
        if (auto it = assets.sounds.find(nm); it != assets.sounds.end()) { emit_push_asset_ref(2, it->second); return true; }
        if (auto it = assets.rooms.find(nm); it != assets.rooms.end()) { emit_push_asset_ref(3, it->second); return true; }
        if (auto it = assets.backgrounds.find(nm); it != assets.backgrounds.end()) { emit_push_asset_ref(4, it->second); return true; }
        if (auto it = assets.paths.find(nm); it != assets.paths.end()) { emit_push_asset_ref(5, it->second); return true; }
        // VM pushref tags are not asset_get_type constants. Verified against
        // the stock cc Draw and Astellion GUI Begin instructions (2024.14 VM).
        if (auto it = assets.fonts.find(nm); it != assets.fonts.end()) { emit_push_asset_ref(6, it->second); return true; }
        if (auto it = assets.timelines.find(nm); it != assets.timelines.end()) { emit_push_asset_ref(7, it->second); return true; }
        if (auto it = assets.shaders.find(nm); it != assets.shaders.end()) { emit_push_asset_ref(8, it->second); return true; }
        if (local_fn_names.count(nm) || assets.scripts.count(nm)) {
            emit_push_func_ref("gml_Script_" + nm);
            return true;
        }
        if (assets.direct_func_refs.count(nm)) {
            emit_push_func_ref(nm);
            return true;
        }
        // 7. Default: instance variable on self (inst = -1)
        emit_push_var(nm, -1, 20);
        return true;
    }

    // Pop .v value from top of stack into an unqualified identifier
    void emit_ident_write(const std::string& nm, ScopeCtx& sc) {
        auto pit = sc.param_indices.find(nm);
        if (pit != sc.param_indices.end()) {
            emit_pop_var("argument" + std::to_string(pit->second), -6, 20);
            return;
        }
        if (nm.size() >= 4 && nm.compare(0, 3, "arg") == 0) {
            bool all_d = true;
            for (size_t k = 3; k < nm.size(); ++k) if (!std::isdigit((unsigned char)nm[k])) { all_d = false; break; }
            if (all_d && !sc.locals.count(nm) && !sc.statics.count(nm)) {
                emit_pop_var("argument" + nm.substr(3), -6, 20);
                return;
            }
        }
        if (sc.statics.count(nm)) {
            emit_pop_var(nm, -16, 20);
            return;
        }
        if (sc.locals.count(nm)) {
            emit_pop_var(nm, -7, 20);
            return;
        }
        if (globalvars.count(nm)) {
            emit_pop_var(nm, -5, 20);
            return;
        }
        if (assets.builtin_vars.count(nm)) {
            emit_pop_var(nm, -6, 20);
            return;
        }
        emit_pop_var(nm, -1, 20);
    }

    // Emit function body as a child CODE entry + bind via `method(...)`
    bool emit_function_impl(const std::string& child_code_name,
                            const std::vector<ParamSpec>& params,
                            const std::vector<StmtPtr>& body,
                            bool bind_global,
                            const std::string& bind_var_name,
                            bool leave_on_stack,
                            ScopeCtx& parent_sc,
                            const std::string& parent_ctor = "",
                            const std::vector<ExprPtr>* parent_args = nullptr,
                            bool bind_static_scope = false) {
        // Branch over child body
        uint32_t skip_br = emit_branch(GmOp::B);
        uint32_t body_start = cur_off();

        ScopeCtx child_sc;
        child_sc.script_prefix = child_code_name;
        for (size_t i = 0; i < params.size(); ++i) {
            child_sc.param_indices[params[i].name] = (int)i;
        }

        // Emit default parameter checks first so parent constructor args can reference defaulted params!
        for (size_t i = 0; i < params.size(); ++i) {
            if (!params[i].default_val) continue;
            std::string aname = "argument" + std::to_string(i);
            emit_push_var(aname, -6, 20);
            emit_push_var("undefined", -6, 20);
            emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Eq) << 8));
            uint32_t bf = emit_branch(GmOp::Bf);
            if (!emit_expr(*params[i].default_val, child_sc)) return false;
            emit_pop_var(aname, -6, 20);
            patch_branch(bf, cur_off());
        }

        // Parent constructor inheritance `: Base(a, b)` (matches GM 2024.14 AddSongPacket bytecode!)
        if (!parent_ctor.empty()) {
            size_t pargc = parent_args ? parent_args->size() : 0;
            for (int i = (int)pargc - 1; i >= 0; --i) {
                if (!emit_expr(*(*parent_args)[i], child_sc)) return false;
            }
            if (local_fn_names.count(parent_ctor) || assets.scripts.count(parent_ctor)) {
                emit_call("gml_Script_" + parent_ctor, (uint16_t)pargc);
                emit_push_func_ref("gml_Script_" + parent_ctor);
            } else {
                emit_call("@@This@@", 0);
                if (!emit_ident_read(parent_ctor, child_sc)) return false;
                emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)pargc));
                if (!emit_ident_read(parent_ctor, child_sc)) return false;
            }
            emit_call("@@CopyStatic@@", 1);
        }

        // Emit grouped static initializers at function entry (matches GM 2024.14 @@SetStatic@@ + isstaticok/setstatic!)
        bool has_top_statics = false;
        for (const auto& s : body) {
            if (s->kind == Stmt::Kind::StaticDecl) {
                has_top_statics = true;
                for (const auto& d : s->decls) child_sc.statics.insert(d.first);
            }
        }
        if (has_top_statics) {
            child_sc.has_static_init_block = true;
            emit_call("@@SetStatic@@", 0);
            emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFFAu)); // isstaticok
            uint32_t bt_st = emit_branch(GmOp::Bt);
            emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF9u)); // setstatic
            for (const auto& s : body) {
                if (s->kind != Stmt::Kind::StaticDecl) continue;
                for (const auto& d : s->decls) {
                    if (d.second) {
                        if (d.second->kind == Expr::Kind::FuncLit) {
                            const Expr& fl = *d.second;
                            std::string cname = fl.fn_name.empty()
                                ? ("gml_Script_" + d.first + "@anon@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name)
                                : ("gml_Script_" + fl.fn_name + "@anon@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name);
                            if (!emit_function_impl(cname, fl.params, fl.body, false, "", true, child_sc,
                                                    fl.parent_ctor, &fl.parent_args, /*bind_static_scope=*/true)) return false;
                        } else {
                            if (!emit_expr(*d.second, child_sc)) return false;
                        }
                        emit_pop_var(d.first, -16, 20);
                    }
                }
            }
            patch_branch(bt_st, cur_off());
        } else if (!parent_ctor.empty()) {
            emit_call("@@SetStatic@@", 0);
        }

        for (const auto& s : body) {
            if (has_top_statics && s->kind == Stmt::Kind::StaticDecl) continue;
            if (!emit_stmt(*s, child_sc)) return false;
        }
        // Implicit Exit at end of function
        emit32(make_op(GmOp::Exit, GmType::Int32, GmType::Double));

        patch_branch(skip_br, cur_off());

        CompiledChildEntry ch;
        ch.name = child_code_name;
        ch.byte_offset = body_start;
        ch.locals_count = (uint16_t)child_sc.locals.size();
        ch.args_count = (uint16_t)params.size();
        ch.is_global_script = bind_global;
        out.children.push_back(std::move(ch));

        // Bind via method(target, gml_Script_...)
        // Args pushed right-to-left: arg1 = func, arg0 = scope (-1 global, -16 static method, @@This@@ closure)
        emit_push_func_ref(child_code_name);
        if (bind_global) {
            emit_push_i16_as_v(-1);
        } else if (bind_static_scope) {
            emit_push_i16_as_v(-16);
        } else {
            emit_call("@@This@@", 0);
        }
        emit_call("method", 2);

        if (!bind_var_name.empty()) {
            if (leave_on_stack) emit32(make_op(GmOp::Dup, GmType::Var, GmType::Double, 0));
            if (bind_global) {
                emit_pop_var(bind_var_name, -1, 20);
            } else {
                emit_ident_write(bind_var_name, parent_sc);
            }
        } else if (!leave_on_stack) {
            emit_popz();
        }
        return true;
    }

    // Emit binary op on two .v values already on stack (lhs below rhs)
    void emit_binop_v(TokKind op) {
        switch (op) {
            case TokKind::Plus:    emit32(make_op(GmOp::Add, GmType::Var, GmType::Var)); break;
            case TokKind::Minus:   emit32(make_op(GmOp::Sub, GmType::Var, GmType::Var)); break;
            case TokKind::Star:    emit32(make_op(GmOp::Mul, GmType::Var, GmType::Var)); break;
            case TokKind::Slash:   emit32(make_op(GmOp::Div, GmType::Var, GmType::Var)); break;
            case TokKind::KwDiv:   emit32(make_op(GmOp::Rem, GmType::Var, GmType::Var)); break;
            case TokKind::Percent:
            case TokKind::KwMod:   emit32(make_op(GmOp::Mod, GmType::Var, GmType::Var)); break;
            case TokKind::Amp:     emit32(make_op(GmOp::And, GmType::Var, GmType::Var)); break;
            case TokKind::Pipe:    emit32(make_op(GmOp::Or,  GmType::Var, GmType::Var)); break;
            case TokKind::Caret:   emit32(make_op(GmOp::Xor, GmType::Var, GmType::Var)); break;
            case TokKind::Shl:     emit32(make_op(GmOp::Shl, GmType::Var, GmType::Var)); break;
            case TokKind::Shr:     emit32(make_op(GmOp::Shr, GmType::Var, GmType::Var)); break;
            case TokKind::Eq:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Eq) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::Neq:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Neq) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::Lt:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Lt) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::Lte:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Lte) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::Gt:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Gt) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::Gte:
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Gte) << 8));
                emit_conv(GmType::Bool, GmType::Var); break;
            case TokKind::XorXor:
                emit_conv(GmType::Var, GmType::Bool);
                emit32(make_op(GmOp::Xor, GmType::Bool, GmType::Bool));
                emit_conv(GmType::Bool, GmType::Var); break;
            default: break;
        }
    }

    static TokKind compound_to_binop(TokKind op) {
        switch (op) {
            case TokKind::PlusEq:    return TokKind::Plus;
            case TokKind::MinusEq:   return TokKind::Minus;
            case TokKind::StarEq:    return TokKind::Star;
            case TokKind::SlashEq:   return TokKind::Slash;
            case TokKind::PercentEq: return TokKind::Percent;
            case TokKind::AmpEq:     return TokKind::Amp;
            case TokKind::PipeEq:    return TokKind::Pipe;
            case TokKind::CaretEq:   return TokKind::Caret;
            default: return TokKind::Eof;
        }
    }

    // Alarm slots are virtual engine fields, not GM arrays. Inside with(),
    // alarm_set/get naturally operate on the current instance.
    static bool is_alarm(const Expr& base, const ScopeCtx& sc) {
        if (base.sval != "alarm") return false;
        if (base.kind == Expr::Kind::Member)
            return base.lhs->kind == Expr::Kind::Ident && base.lhs->sval == "self";
        return base.kind == Expr::Kind::Ident && !sc.locals.count("alarm")
            && !sc.statics.count("alarm") && !sc.param_indices.count("alarm");
    }

    bool is_builtin_engine_array(const Expr& base, const ScopeCtx& sc) const {
        if (base.kind != Expr::Kind::Ident) return false;
        const std::string& nm = base.sval;
        return assets.builtin_array_vars.count(nm) && !sc.locals.count(nm)
            && !sc.statics.count(nm) && !sc.param_indices.count(nm);
    }

    // Store value sitting in `val_tmp` (local var) into arbitrary lvalue `lhs`
    bool emit_lvalue_store(const Expr& lhs, const std::string& val_tmp, ScopeCtx& sc) {
        if (lhs.kind == Expr::Kind::Ident) {
            emit_push_var(val_tmp, -7, 20);
            emit_ident_write(lhs.sval, sc);
            return true;
        }
        if (lhs.kind == Expr::Kind::Member) {
            if (lhs.lhs->kind == Expr::Kind::Ident && lhs.lhs->sval == "global") {
                emit_push_var(val_tmp, -7, 20);
                emit_pop_var(lhs.sval, -5, 20);
                return true;
            }
            if (lhs.lhs->kind == Expr::Kind::Ident && lhs.lhs->sval == "self") {
                emit_push_var(val_tmp, -7, 20);
                emit_pop_var(lhs.sval, -1, 20);
                return true;
            }
            if (lhs.lhs->kind == Expr::Kind::Ident && lhs.lhs->sval == "other") {
                emit_push_var(val_tmp, -7, 20);
                emit_pop_var(lhs.sval, -2, 20);
                return true;
            }
            // StackTop write: value first, then receiver, then PushI -9, then Pop.v.v inst=0 top5=16
            emit_push_var(val_tmp, -7, 20);
            if (!emit_expr(*lhs.lhs, sc)) return false;
            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
            emit_pop_var(lhs.sval, 0, 16);
            return true;
        }
        if (lhs.kind == Expr::Kind::Index) {
            if (lhs.acc == AccKind::Array) {
                if (lhs.args.size() == 1) {
                    if (is_alarm(*lhs.lhs, sc)) {
                        emit_push_var(val_tmp, -7, 20);
                        if (!emit_expr(*lhs.args[0], sc)) return false;
                        emit_call("alarm_set", 2);
                        emit_popz();
                        return true;
                    }
                    // Native GM2024 [array] Pop.v.v (top5=0): auto-creates uninitialized arrays on first write
                    // (e.g. `global.mapunlock[u] = u;`, `obj.arr[i] = v;`, `arr[i] = v;`, `var a; a[i] = v;`).
                    if (lhs.lhs->kind == Expr::Kind::Member) {
                        emit_push_var(val_tmp, -7, 20);
                        if (lhs.lhs->lhs->kind == Expr::Kind::Ident && lhs.lhs->lhs->sval == "global") {
                            emit_call("@@Global@@", 0);
                        } else if (lhs.lhs->lhs->kind == Expr::Kind::Ident && lhs.lhs->lhs->sval == "self") {
                            emit_call("@@This@@", 0);
                        } else if (lhs.lhs->lhs->kind == Expr::Kind::Ident && lhs.lhs->lhs->sval == "other") {
                            emit_call("@@Other@@", 0);
                        } else {
                            if (!emit_expr(*lhs.lhs->lhs, sc)) return false;
                        }
                        emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                        if (!emit_expr(*lhs.args[0], sc)) return false;
                        emit_conv(GmType::Var, GmType::Int32);
                        emit_pop_array(lhs.lhs->sval, -1);
                        return true;
                    }
                    if (lhs.lhs->kind == Expr::Kind::Ident) {
                        const std::string& nm = lhs.lhs->sval;
                        bool is_argn = (nm.size() >= 4 && nm.compare(0, 3, "arg") == 0);
                        if (is_argn) {
                            for (size_t k = 3; k < nm.size(); ++k) {
                                if (!std::isdigit((unsigned char)nm[k])) { is_argn = false; break; }
                            }
                        }
                        if (sc.locals.count(nm)) {
                            emit_push_var(val_tmp, -7, 20);
                            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-7));
                            if (!emit_expr(*lhs.args[0], sc)) return false;
                            emit_conv(GmType::Var, GmType::Int32);
                            emit_pop_array(nm, -7);
                            return true;
                        }
                        if (globalvars.count(nm)) {
                            emit_push_var(val_tmp, -7, 20);
                            emit_call("@@Global@@", 0);
                            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                            if (!emit_expr(*lhs.args[0], sc)) return false;
                            emit_conv(GmType::Var, GmType::Int32);
                            emit_pop_array(nm, -1);
                            return true;
                        }
                        if (is_builtin_engine_array(*lhs.lhs, sc)) {
                            emit_push_var(val_tmp, -7, 20);
                            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-6));
                            if (!emit_expr(*lhs.args[0], sc)) return false;
                            emit_conv(GmType::Var, GmType::Int32);
                            emit_pop_array(nm, -6);
                            return true;
                        }
                        if (!sc.param_indices.count(nm) && !is_argn && !sc.statics.count(nm) && !assets.builtin_vars.count(nm)) {
                            emit_push_var(val_tmp, -7, 20);
                            emit_call("@@This@@", 0);
                            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                            if (!emit_expr(*lhs.args[0], sc)) return false;
                            emit_conv(GmType::Var, GmType::Int32);
                            emit_pop_array(nm, -1);
                            return true;
                        }
                    }
                    // Fallback for already-evaluated expressions / nested arrays / params / statics / builtins
                    emit_push_var(val_tmp, -7, 20);
                    if (!emit_expr(*lhs.args[0], sc)) return false;
                    if (!emit_expr(*lhs.lhs, sc)) return false;
                    emit_call("array_set", 3);
                    emit_popz();
                    return true;
                } else if (lhs.args.size() == 2) {
                    // Sparse-safe 2D comma array write `a[i, j] = val`:
                    // auto-initializes row `a[i] = []` if not yet an array!
                    std::string atmp = sc.alloc_temp();
                    std::string itmp = sc.alloc_temp();
                    std::string jtmp = sc.alloc_temp();
                    std::string rtmp = sc.alloc_temp();
                    if (!emit_expr(*lhs.args[0], sc)) return false;
                    emit_pop_var(itmp, -7, 20);
                    if (!emit_expr(*lhs.args[1], sc)) return false;
                    emit_pop_var(jtmp, -7, 20);
                    if (!emit_expr(*lhs.lhs, sc)) return false;
                    emit_pop_var(atmp, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_get", 2);
                    emit_pop_var(rtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit_call("is_array", 1);
                    emit_conv(GmType::Var, GmType::Bool);
                    uint32_t bt_arr = emit_branch(GmOp::Bt);
                    emit_call("@@NewGMLArray@@", 0);
                    emit_pop_var(rtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_set", 3);
                    emit_popz();
                    patch_branch(bt_arr, cur_off());
                    emit_push_var(val_tmp, -7, 20);
                    emit_push_var(jtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit_call("array_set", 3);
                    emit_popz();
                    return true;
                }
            } else if (lhs.acc == AccKind::Struct && lhs.args.size() == 1) {
                // variable_struct_set(s, k, val) -> push val, k, s
                emit_push_var(val_tmp, -7, 20);
                if (!emit_expr(*lhs.args[0], sc)) return false;
                if (!emit_expr(*lhs.lhs, sc)) return false;
                emit_call("variable_struct_set", 3);
                emit_popz();
                return true;
            } else if (lhs.acc == AccKind::Map && lhs.args.size() == 1) {
                emit_push_var(val_tmp, -7, 20);
                if (!emit_expr(*lhs.args[0], sc)) return false;
                if (!emit_expr(*lhs.lhs, sc)) return false;
                emit_call("ds_map_set", 3);
                emit_popz();
                return true;
            } else if (lhs.acc == AccKind::List && lhs.args.size() == 1) {
                emit_push_var(val_tmp, -7, 20);
                if (!emit_expr(*lhs.args[0], sc)) return false;
                if (!emit_expr(*lhs.lhs, sc)) return false;
                emit_call("ds_list_set", 3);
                emit_popz();
                return true;
            } else if (lhs.acc == AccKind::Grid && lhs.args.size() == 2) {
                emit_push_var(val_tmp, -7, 20);
                if (!emit_expr(*lhs.args[1], sc)) return false;
                if (!emit_expr(*lhs.args[0], sc)) return false;
                if (!emit_expr(*lhs.lhs, sc)) return false;
                emit_call("ds_grid_set", 4);
                emit_popz();
                return true;
            }
        }
        err = "Invalid assignment target at line " + std::to_string(lhs.line);
        return false;
    }

    // Emit expression, leaving exactly ONE `.v` value on the stack
    bool emit_expr(const Expr& e, ScopeCtx& sc) {
        switch (e.kind) {
            case Expr::Kind::Num:
                if (e.is_int && e.ival >= -2147483648LL && e.ival <= 2147483647LL) {
                    emit_push_i32_as_v((int32_t)e.ival);
                } else if (e.is_int) {
                    emit_push_i64_as_v(e.ival);
                } else {
                    emit_push_double_as_v(e.dval);
                }
                return true;

            case Expr::Kind::Bool:
                emit_push_bool_as_v(e.bval);
                return true;

            case Expr::Kind::Undefined:
                emit_push_var("undefined", -6, 20);
                return true;

            case Expr::Kind::Str:
                emit_push_str_as_v(e.sval);
                return true;

            case Expr::Kind::Ident:
                return emit_ident_read(e.sval, sc);

            case Expr::Kind::ArrayLit:
                for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                    if (!emit_expr(*e.args[i], sc)) return false;
                }
                emit_call("@@NewGMLArray@@", (uint16_t)e.args.size());
                return true;

            case Expr::Kind::StructLit: {
                // Create empty struct with @@NewGMLObject@@() then populate fields cleanly!
                std::string stmp = sc.alloc_temp();
                emit_call("@@NewGMLObject@@", 0);
                emit_pop_var(stmp, -7, 20);
                for (const auto& kv : e.kv_pairs) {
                    if (!emit_expr(*kv.second, sc)) return false;
                    emit_push_str_as_v(kv.first);
                    emit_push_var(stmp, -7, 20);
                    emit_call("variable_struct_set", 3);
                    emit_popz();
                }
                emit_push_var(stmp, -7, 20);
                return true;
            }

            case Expr::Kind::Unary:
                if (!emit_expr(*e.lhs, sc)) return false;
                if (e.op == TokKind::Minus) {
                    emit32(make_op(GmOp::Neg, GmType::Var, GmType::Var));
                } else if (e.op == TokKind::Bang) {
                    emit_conv(GmType::Var, GmType::Bool);
                    emit32(make_op(GmOp::Not, GmType::Bool, GmType::Bool));
                    emit_conv(GmType::Bool, GmType::Var);
                } else if (e.op == TokKind::Tilde) {
                    // GMVM17 bitwise NOT operates on Int32 (Not.v is logical NOT!)
                    emit_conv(GmType::Var, GmType::Int32);
                    emit32(make_op(GmOp::Not, GmType::Int32, GmType::Int32));
                    emit_conv(GmType::Int32, GmType::Var);
                }
                return true;

            case Expr::Kind::Binary:
                if (e.op == TokKind::Comma) {
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_popz();
                    return emit_expr(*e.rhs, sc);
                }
                if (e.op == TokKind::XorXor) {
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    emit32(make_op(GmOp::Xor, GmType::Bool, GmType::Bool));
                    emit_conv(GmType::Bool, GmType::Var);
                    return true;
                }
                if (e.op == TokKind::AndAnd) {
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    uint32_t bf = emit_branch(GmOp::Bf);
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    uint32_t bend = emit_branch(GmOp::B);
                    patch_branch(bf, cur_off());
                    emit32(make_op(GmOp::Push, GmType::Int16, GmType::Double, 0));
                    patch_branch(bend, cur_off());
                    emit_conv(GmType::Bool, GmType::Var);
                    return true;
                }
                if (e.op == TokKind::OrOr) {
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    uint32_t bt = emit_branch(GmOp::Bt);
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    uint32_t bend = emit_branch(GmOp::B);
                    patch_branch(bt, cur_off());
                    emit32(make_op(GmOp::Push, GmType::Int16, GmType::Double, 1));
                    patch_branch(bend, cur_off());
                    emit_conv(GmType::Bool, GmType::Var);
                    return true;
                }
                if (!emit_expr(*e.lhs, sc)) return false;
                if (!emit_expr(*e.rhs, sc)) return false;
                emit_binop_v(e.op);
                return true;

            case Expr::Kind::Ternary: {
                if (!emit_expr(*e.cond, sc)) return false;
                emit_conv(GmType::Var, GmType::Bool);
                uint32_t bf = emit_branch(GmOp::Bf);
                if (!emit_expr(*e.lhs, sc)) return false;
                uint32_t bend = emit_branch(GmOp::B);
                patch_branch(bf, cur_off());
                if (!emit_expr(*e.rhs, sc)) return false;
                patch_branch(bend, cur_off());
                return true;
            }

            case Expr::Kind::NullCoal: {
                std::string tmp = sc.alloc_temp();
                if (!emit_expr(*e.lhs, sc)) return false;
                emit_pop_var(tmp, -7, 20);
                emit_push_var(tmp, -7, 20);
                emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF6u)); // isnullish -> bool
                uint32_t bf = emit_branch(GmOp::Bf);
                // isnullish peeks at the operand. Discard it only on fallback.
                emit_popz();
                if (!emit_expr(*e.rhs, sc)) return false;
                patch_branch(bf, cur_off());
                return true;
            }

            case Expr::Kind::Member: {
                if (e.lhs->kind == Expr::Kind::Ident && e.lhs->sval == "global") {
                    emit_push_var(e.sval, -5, 20);
                    return true;
                }
                if (e.lhs->kind == Expr::Kind::Ident && e.lhs->sval == "self") {
                    emit_push_var(e.sval, -1, 20);
                    return true;
                }
                if (e.lhs->kind == Expr::Kind::Ident && e.lhs->sval == "other") {
                    emit_push_var(e.sval, -2, 20);
                    return true;
                }
                if (!emit_expr(*e.lhs, sc)) return false;
                emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                emit_push_var(e.sval, 0, 16);
                return true;
            }

            case Expr::Kind::Index: {
                if (e.acc == AccKind::Array) {
                    if (e.args.size() == 1) {
                        if (is_builtin_engine_array(*e.lhs, sc)) {
                            emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-6));
                            if (!emit_expr(*e.args[0], sc)) return false;
                            emit_conv(GmType::Var, GmType::Int32);
                            emit_push_array(e.lhs->sval, -6);
                            return true;
                        }
                        if (!emit_expr(*e.args[0], sc)) return false;
                        if (is_alarm(*e.lhs, sc)) emit_call("alarm_get", 1);
                        else {
                            if (!emit_expr(*e.lhs, sc)) return false;
                            emit_call("array_get", 2);
                        }
                        return true;
                    } else if (e.args.size() == 2) {
                        if (!emit_expr(*e.args[1], sc)) return false;
                        if (!emit_expr(*e.args[0], sc)) return false;
                        if (!emit_expr(*e.lhs, sc)) return false;
                        emit_call("array_get", 2);
                        emit_call("array_get", 2);
                        return true;
                    }
                } else if (e.acc == AccKind::Struct && e.args.size() == 1) {
                    if (!emit_expr(*e.args[0], sc)) return false;
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_call("variable_struct_get", 2);
                    return true;
                } else if (e.acc == AccKind::Map && e.args.size() == 1) {
                    if (!emit_expr(*e.args[0], sc)) return false;
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_call("ds_map_find_value", 2);
                    return true;
                } else if (e.acc == AccKind::List && e.args.size() == 1) {
                    if (!emit_expr(*e.args[0], sc)) return false;
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_call("ds_list_find_value", 2);
                    return true;
                } else if (e.acc == AccKind::Grid && e.args.size() == 2) {
                    if (!emit_expr(*e.args[1], sc)) return false;
                    if (!emit_expr(*e.args[0], sc)) return false;
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_call("ds_grid_get", 3);
                    return true;
                }
                err = "Unsupported index accessor arity at line " + std::to_string(e.line);
                return false;
            }

            case Expr::Kind::Call: {
                // Direct named call: foo(a, b)
                if (e.lhs->kind == Expr::Kind::Ident) {
                    const std::string& fn = e.lhs->sval;
                    // Compile-time directives & constant-folded intrinsics matching GM 2024.14 VM
                    if (fn == "gml_pragma") {
                        emit_push_var("undefined", -6, 20);
                        return true;
                    }
                    if (fn == "code_is_compiled" && e.args.empty()) {
                        emit_push_bool_as_v(false);
                        return true;
                    }
                    if (fn == "ln" && e.args.size() == 1 && e.args[0]->kind == Expr::Kind::Num && e.args[0]->dval > 0.0) {
                        emit_push_double_as_v(std::log(e.args[0]->dval));
                        return true;
                    }
                    // 1. Local / parameter / static callable -> CallV on self
                    if (sc.locals.count(fn) || sc.param_indices.count(fn) || sc.statics.count(fn)) {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call("@@This@@", 0);
                        emit_ident_read(fn, sc);
                        emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                        return true;
                    }
                    // 2. Global script (defined in this GlobalScript or base WAD SCPT)
                    if (local_fn_names.count(fn) || assets.scripts.count(fn)) {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call("gml_Script_" + fn, (uint16_t)e.args.size());
                        return true;
                    }
                    // 3. VM built-in or native extension function (known in base WAD FUNC or core table)
                    if (assets.builtin_funcs.count(fn)) {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call(fn, (uint16_t)e.args.size());
                        return true;
                    }
                    // 4. Instance method stored on `self` (e.g. touch_draw(), CreateChartTween(), addExtraMod()) -> CallV!
                    for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                        if (!emit_expr(*e.args[i], sc)) return false;
                    }
                    emit_call("@@This@@", 0);
                    emit_push_var(fn, -1, 20);
                    emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                    return true;
                }
                // Method call: obj.fn(a, b) -> CallV with [args..., receiver, method]
                if (e.lhs->kind == Expr::Kind::Member) {
                    if (e.lhs->lhs->kind == Expr::Kind::Ident && e.lhs->lhs->sval == "global") {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call("@@Global@@", 0);
                        emit_push_var(e.lhs->sval, -5, 20);
                        emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                        return true;
                    }
                    if (e.lhs->lhs->kind == Expr::Kind::Ident && e.lhs->lhs->sval == "self") {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call("@@This@@", 0);
                        emit_push_var(e.lhs->sval, -1, 20);
                        emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                        return true;
                    }
                    if (e.lhs->lhs->kind == Expr::Kind::Ident && e.lhs->lhs->sval == "other") {
                        for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                            if (!emit_expr(*e.args[i], sc)) return false;
                        }
                        emit_call("@@Other@@", 0);
                        emit_push_var(e.lhs->sval, -2, 20);
                        emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                        return true;
                    }
                    std::string rtmp = sc.alloc_temp();
                    if (!emit_expr(*e.lhs->lhs, sc)) return false;
                    emit_pop_var(rtmp, -7, 20);
                    for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                        if (!emit_expr(*e.args[i], sc)) return false;
                    }
                    emit_push_var(rtmp, -7, 20);
                    emit32(make_op(GmOp::Dup, GmType::Var, GmType::Double, 0));
                    emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                    emit_push_var(e.lhs->sval, 0, 16);
                    emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                    return true;
                }
                // Arbitrary callable expression: expr(a, b) -> [args..., self, callable]
                for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                    if (!emit_expr(*e.args[i], sc)) return false;
                }
                emit_call("@@This@@", 0);
                if (!emit_expr(*e.lhs, sc)) return false;
                emit32(make_op(GmOp::CallV, GmType::Var, GmType::Double, (uint16_t)e.args.size()));
                return true;
            }

            case Expr::Kind::NewExpr: {
                for (int i = (int)e.args.size() - 1; i >= 0; --i) {
                    if (!emit_expr(*e.args[i], sc)) return false;
                }
                if (!emit_expr(*e.lhs, sc)) return false;
                emit_call("@@NewGMLObject@@", (uint16_t)(e.args.size() + 1));
                return true;
            }

            case Expr::Kind::Assign: {
                std::string vtmp = sc.alloc_temp();
                if (e.op == TokKind::Assign) {
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_pop_var(vtmp, -7, 20);
                    if (!emit_lvalue_store(*e.lhs, vtmp, sc)) return false;
                    emit_push_var(vtmp, -7, 20);
                    return true;
                }
                // Side-effect-safe compound assignment (`+=`, `-=`, ..., `??=`):
                // evaluate receiver (obj.field) or index (arr[idx]) ONCE into temps.
                if (e.lhs->kind == Expr::Kind::Member &&
                    !(e.lhs->lhs->kind == Expr::Kind::Ident &&
                      (e.lhs->lhs->sval == "global" || e.lhs->lhs->sval == "self" || e.lhs->lhs->sval == "other"))) {
                    std::string rtmp = sc.alloc_temp();
                    if (!emit_expr(*e.lhs->lhs, sc)) return false;
                    emit_pop_var(rtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                    emit_push_var(e.lhs->sval, 0, 16);
                    if (e.op == TokKind::NullCoalEq) {
                        emit_pop_var(vtmp, -7, 20);
                        emit_push_var(vtmp, -7, 20);
                        emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF6u));
                        uint32_t bf = emit_branch(GmOp::Bf);
                        emit_popz();
                        if (!emit_expr(*e.rhs, sc)) return false;
                        emit_pop_var(vtmp, -7, 20);
                        emit_push_var(vtmp, -7, 20);
                        emit_push_var(rtmp, -7, 20);
                        emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                        emit_pop_var(e.lhs->sval, 0, 16);
                        emit_push_var(vtmp, -7, 20);
                        patch_branch(bf, cur_off());
                        return true;
                    }
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_binop_v(compound_to_binop(e.op));
                    emit_pop_var(vtmp, -7, 20);
                    emit_push_var(vtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                    emit_pop_var(e.lhs->sval, 0, 16);
                    emit_push_var(vtmp, -7, 20);
                    return true;
                }
                if (e.lhs->kind == Expr::Kind::Index && e.lhs->acc == AccKind::Array &&
                    e.lhs->args.size() == 1 && !is_alarm(*e.lhs->lhs, sc) && !is_builtin_engine_array(*e.lhs->lhs, sc)) {
                    std::string atmp = sc.alloc_temp();
                    std::string itmp = sc.alloc_temp();
                    if (!emit_expr(*e.lhs->lhs, sc)) return false;
                    emit_pop_var(atmp, -7, 20);
                    if (!emit_expr(*e.lhs->args[0], sc)) return false;
                    emit_pop_var(itmp, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_get", 2);
                    if (e.op == TokKind::NullCoalEq) {
                        emit_pop_var(vtmp, -7, 20);
                        emit_push_var(vtmp, -7, 20);
                        emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF6u));
                        uint32_t bf = emit_branch(GmOp::Bf);
                        emit_popz();
                        if (!emit_expr(*e.rhs, sc)) return false;
                        emit_pop_var(vtmp, -7, 20);
                        emit_push_var(vtmp, -7, 20);
                        emit_push_var(itmp, -7, 20);
                        emit_push_var(atmp, -7, 20);
                        emit_call("array_set", 3);
                        emit_popz();
                        emit_push_var(vtmp, -7, 20);
                        patch_branch(bf, cur_off());
                        return true;
                    }
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_binop_v(compound_to_binop(e.op));
                    emit_pop_var(vtmp, -7, 20);
                    emit_push_var(vtmp, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_set", 3);
                    emit_popz();
                    emit_push_var(vtmp, -7, 20);
                    return true;
                }
                if (e.op == TokKind::NullCoalEq) {
                    if (!emit_expr(*e.lhs, sc)) return false;
                    emit_pop_var(vtmp, -7, 20);
                    emit_push_var(vtmp, -7, 20);
                    emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF6u));
                    uint32_t bf = emit_branch(GmOp::Bf);
                    emit_popz();
                    if (!emit_expr(*e.rhs, sc)) return false;
                    emit_pop_var(vtmp, -7, 20);
                    if (!emit_lvalue_store(*e.lhs, vtmp, sc)) return false;
                    emit_push_var(vtmp, -7, 20);
                    patch_branch(bf, cur_off());
                    return true;
                }
                if (!emit_expr(*e.lhs, sc)) return false;
                if (!emit_expr(*e.rhs, sc)) return false;
                emit_binop_v(compound_to_binop(e.op));
                emit_pop_var(vtmp, -7, 20);
                if (!emit_lvalue_store(*e.lhs, vtmp, sc)) return false;
                emit_push_var(vtmp, -7, 20);
                return true;
            }

            case Expr::Kind::Update: {
                std::string old_t = sc.alloc_temp();
                std::string new_t = sc.alloc_temp();
                TokKind bop = (e.op == TokKind::PlusPlus) ? TokKind::Plus : TokKind::Minus;
                if (e.lhs->kind == Expr::Kind::Member &&
                    !(e.lhs->lhs->kind == Expr::Kind::Ident &&
                      (e.lhs->lhs->sval == "global" || e.lhs->lhs->sval == "self" || e.lhs->lhs->sval == "other"))) {
                    std::string rtmp = sc.alloc_temp();
                    if (!emit_expr(*e.lhs->lhs, sc)) return false;
                    emit_pop_var(rtmp, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                    emit_push_var(e.lhs->sval, 0, 16);
                    emit_pop_var(old_t, -7, 20);
                    emit_push_var(old_t, -7, 20);
                    emit_push_i16_as_v(1);
                    emit_binop_v(bop);
                    emit_pop_var(new_t, -7, 20);
                    emit_push_var(new_t, -7, 20);
                    emit_push_var(rtmp, -7, 20);
                    emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                    emit_pop_var(e.lhs->sval, 0, 16);
                    emit_push_var(e.prefix ? new_t : old_t, -7, 20);
                    return true;
                }
                if (e.lhs->kind == Expr::Kind::Index && e.lhs->acc == AccKind::Array &&
                    e.lhs->args.size() == 1 && !is_alarm(*e.lhs->lhs, sc) && !is_builtin_engine_array(*e.lhs->lhs, sc)) {
                    std::string atmp = sc.alloc_temp();
                    std::string itmp = sc.alloc_temp();
                    if (!emit_expr(*e.lhs->lhs, sc)) return false;
                    emit_pop_var(atmp, -7, 20);
                    if (!emit_expr(*e.lhs->args[0], sc)) return false;
                    emit_pop_var(itmp, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_get", 2);
                    emit_pop_var(old_t, -7, 20);
                    emit_push_var(old_t, -7, 20);
                    emit_push_i16_as_v(1);
                    emit_binop_v(bop);
                    emit_pop_var(new_t, -7, 20);
                    emit_push_var(new_t, -7, 20);
                    emit_push_var(itmp, -7, 20);
                    emit_push_var(atmp, -7, 20);
                    emit_call("array_set", 3);
                    emit_popz();
                    emit_push_var(e.prefix ? new_t : old_t, -7, 20);
                    return true;
                }
                if (!emit_expr(*e.lhs, sc)) return false;
                emit_pop_var(old_t, -7, 20);
                emit_push_var(old_t, -7, 20);
                emit_push_i16_as_v(1);
                emit_binop_v(bop);
                emit_pop_var(new_t, -7, 20);
                if (!emit_lvalue_store(*e.lhs, new_t, sc)) return false;
                emit_push_var(e.prefix ? new_t : old_t, -7, 20);
                return true;
            }

            case Expr::Kind::FuncLit: {
                std::string cname = e.fn_name.empty()
                    ? ("gml_Script_anon@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name)
                    : ("gml_Script_" + e.fn_name);
                return emit_function_impl(cname, e.params, e.body, false, "", true, sc,
                                          e.parent_ctor, &e.parent_args, false);
            }
        }
        return false;
    }

    bool emit_stmt(const Stmt& st, ScopeCtx& sc) {
        switch (st.kind) {
            case Stmt::Kind::Empty:
                return true;

            case Stmt::Kind::Block:
                for (const auto& s : st.stmts) {
                    if (!emit_stmt(*s, sc)) return false;
                }
                return true;

            case Stmt::Kind::VarDecl:
                for (const auto& d : st.decls) {
                    sc.alloc_local(d.first);
                    if (d.second) {
                        if (!emit_expr(*d.second, sc)) return false;
                        emit_pop_var(d.first, -7, 20);
                    }
                }
                return true;

            case Stmt::Kind::StaticDecl:
                for (const auto& d : st.decls) {
                    sc.statics.insert(d.first);
                    if (d.second) {
                        // Guard initialization via @@SetStatic@@ + @@isstaticok@@ / @@setstatic@@
                        emit_call("@@SetStatic@@", 0);
                        emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFFAu));
                        uint32_t bt = emit_branch(GmOp::Bt);
                        emit32(make_op(GmOp::Break, GmType::Int16, GmType::Double, 0xFFF9u));
                        if (d.second->kind == Expr::Kind::FuncLit) {
                            const Expr& fl = *d.second;
                            std::string cname = fl.fn_name.empty()
                                ? ("gml_Script_" + d.first + "@anon@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name)
                                : ("gml_Script_" + fl.fn_name + "@anon@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name);
                            if (!emit_function_impl(cname, fl.params, fl.body, false, "", true, sc,
                                                    fl.parent_ctor, &fl.parent_args, /*bind_static_scope=*/true)) return false;
                        } else {
                            if (!emit_expr(*d.second, sc)) return false;
                        }
                        emit_pop_var(d.first, -16, 20);
                        patch_branch(bt, cur_off());
                    }
                }
                return true;

            case Stmt::Kind::FuncDecl: {
                bool is_glb = opts.is_global_script && sc.is_root_scope;
                if (!sc.is_root_scope) {
                    // Nested `function inner() {}` inside a function binds to local scope (GM 2024 semantics)
                    sc.alloc_local(st.fn_name);
                }
                std::string cname = is_glb
                    ? ("gml_Script_" + st.fn_name)
                    : ("gml_Script_" + st.fn_name + "@vst" + std::to_string(anon_counter++) + "@" + opts.entry_name);
                return emit_function_impl(cname, st.params, st.fn_body, is_glb, st.fn_name, false, sc,
                                          st.parent_ctor, &st.parent_args, false);
            }

            case Stmt::Kind::ExprStmt:
                if (!emit_expr(*st.expr, sc)) return false;
                emit_popz();
                return true;

            case Stmt::Kind::If: {
                if (!emit_expr(*st.cond, sc)) return false;
                emit_conv(GmType::Var, GmType::Bool);
                uint32_t bf = emit_branch(GmOp::Bf);
                if (!emit_stmt(*st.then_stmt, sc)) return false;
                if (st.else_stmt) {
                    uint32_t bend = emit_branch(GmOp::B);
                    patch_branch(bf, cur_off());
                    if (!emit_stmt(*st.else_stmt, sc)) return false;
                    patch_branch(bend, cur_off());
                } else {
                    patch_branch(bf, cur_off());
                }
                return true;
            }

            case Stmt::Kind::While: {
                uint32_t loop_start = cur_off();
                sc.loops.push_back(LoopCtx{{}, {}, false, false, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});
                if (!emit_expr(*st.cond, sc)) return false;
                emit_conv(GmType::Var, GmType::Bool);
                uint32_t bf = emit_branch(GmOp::Bf);
                if (!emit_stmt(*st.body_stmt, sc)) return false;
                uint32_t back = emit_branch(GmOp::B);
                patch_branch(back, loop_start);
                uint32_t loop_end = cur_off();
                patch_branch(bf, loop_end);
                for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, loop_end);
                for (uint32_t p : sc.loops.back().continue_patches) patch_branch(p, loop_start);
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::DoUntil: {
                uint32_t body_start = cur_off();
                sc.loops.push_back(LoopCtx{{}, {}, false, false, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});
                if (!emit_stmt(*st.body_stmt, sc)) return false;
                uint32_t cond_start = cur_off();
                if (!emit_expr(*st.cond, sc)) return false;
                emit_conv(GmType::Var, GmType::Bool);
                uint32_t bf = emit_branch(GmOp::Bf);
                patch_branch(bf, body_start);
                uint32_t loop_end = cur_off();
                for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, loop_end);
                for (uint32_t p : sc.loops.back().continue_patches) patch_branch(p, cond_start);
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::Repeat: {
                std::string cnt_t = sc.alloc_temp();
                if (!emit_expr(*st.cond, sc)) return false;
                emit_pop_var(cnt_t, -7, 20);
                uint32_t loop_start = cur_off();
                sc.loops.push_back(LoopCtx{{}, {}, false, false, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});
                emit_push_var(cnt_t, -7, 20);
                emit_push_i16_as_v(0);
                emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Gt) << 8));
                uint32_t bf = emit_branch(GmOp::Bf);
                if (!emit_stmt(*st.body_stmt, sc)) return false;
                uint32_t step_pos = cur_off();
                emit_push_var(cnt_t, -7, 20);
                emit_push_i16_as_v(1);
                emit32(make_op(GmOp::Sub, GmType::Var, GmType::Var));
                emit_pop_var(cnt_t, -7, 20);
                uint32_t back = emit_branch(GmOp::B);
                patch_branch(back, loop_start);
                uint32_t loop_end = cur_off();
                patch_branch(bf, loop_end);
                for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, loop_end);
                for (uint32_t p : sc.loops.back().continue_patches) patch_branch(p, step_pos);
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::For: {
                if (st.init_stmt && !emit_stmt(*st.init_stmt, sc)) return false;
                uint32_t cond_pos = cur_off();
                sc.loops.push_back(LoopCtx{{}, {}, false, false, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});
                uint32_t bf = 0;
                bool has_cond = (st.cond != nullptr);
                if (has_cond) {
                    if (!emit_expr(*st.cond, sc)) return false;
                    emit_conv(GmType::Var, GmType::Bool);
                    bf = emit_branch(GmOp::Bf);
                }
                if (!emit_stmt(*st.body_stmt, sc)) return false;
                uint32_t step_pos = cur_off();
                if (st.step) {
                    if (!emit_expr(*st.step, sc)) return false;
                    emit_popz();
                }
                uint32_t back = emit_branch(GmOp::B);
                patch_branch(back, cond_pos);
                uint32_t loop_end = cur_off();
                if (has_cond) patch_branch(bf, loop_end);
                for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, loop_end);
                for (uint32_t p : sc.loops.back().continue_patches) patch_branch(p, step_pos);
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::Switch: {
                std::string sw_tmp = sc.alloc_temp();
                if (!emit_expr(*st.expr, sc)) return false;
                emit_pop_var(sw_tmp, -7, 20);
                sc.loops.push_back(LoopCtx{{}, {}, true, false, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});

                std::vector<uint32_t> case_jumps(st.cases.size(), 0);
                int default_idx = -1;
                for (size_t i = 0; i < st.cases.size(); ++i) {
                    if (!st.cases[i].label) { default_idx = (int)i; continue; }
                    emit_push_var(sw_tmp, -7, 20);
                    if (!emit_expr(*st.cases[i].label, sc)) return false;
                    emit32(make_op(GmOp::Cmp, GmType::Var, GmType::Var, ((uint16_t)GmCmp::Eq) << 8));
                    case_jumps[i] = emit_branch(GmOp::Bt);
                }
                uint32_t def_jump = emit_branch(GmOp::B);
                for (size_t i = 0; i < st.cases.size(); ++i) {
                    if (st.cases[i].label) patch_branch(case_jumps[i], cur_off());
                    else patch_branch(def_jump, cur_off());
                    for (const auto& cs : st.cases[i].stmts) {
                        if (!emit_stmt(*cs, sc)) return false;
                    }
                }
                uint32_t sw_end = cur_off();
                if (default_idx < 0) patch_branch(def_jump, sw_end);
                for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, sw_end);
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::With: {
                if (!emit_expr(*st.expr, sc)) return false;
                // GM 2024.14 PushEnv accepts StackTop (-9) so both instance IDs and structs work!
                emit32(make_op(GmOp::PushI, GmType::Int16, GmType::Double, (uint16_t)-9));
                uint32_t penv = emit_branch(GmOp::PushEnv);
                uint32_t body_start = cur_off();
                sc.loops.push_back(LoopCtx{{}, {}, false, true, sc.try_depth, sc.catch_depth, sc.active_finallies.size()});
                if (!emit_stmt(*st.body_stmt, sc)) return false;
                uint32_t pop_at = cur_off();
                patch_branch(penv, pop_at);
                // `continue` inside with jumps here to advance to the next instance
                for (uint32_t p : sc.loops.back().continue_patches) patch_branch(p, pop_at);
                // PopEnv.e.7 back to body_start
                int32_t rel_w = ((int32_t)body_start - (int32_t)pop_at) / 4;
                emit32(0xBB7F0000u | ((uint32_t)rel_w & 0x007FFFFFu));
                // `break` inside with emits PopEnv.drop (0xBBF00000) and exits the with block
                if (!sc.loops.back().break_patches.empty()) {
                    uint32_t skip_drop = emit_branch(GmOp::B);
                    uint32_t drop_at = cur_off();
                    for (uint32_t p : sc.loops.back().break_patches) patch_branch(p, drop_at);
                    emit32(0xBBF00000u);
                    patch_branch(skip_drop, cur_off());
                }
                sc.loops.pop_back();
                return true;
            }

            case Stmt::Kind::Try: {
                // Push.i finally_off (-1), Conv.i.v, Push.i catch_off, Conv.i.v, Call @@try_hook@@(2), Popz
                emit32(make_op(GmOp::Push, GmType::Int32, GmType::Double));
                uint32_t fin_off_pos = cur_off();
                emit32(0xFFFFFFFFu);
                emit_conv(GmType::Int32, GmType::Var);

                emit32(make_op(GmOp::Push, GmType::Int32, GmType::Double));
                uint32_t catch_off_pos = cur_off();
                emit32(0xFFFFFFFFu);
                emit_conv(GmType::Int32, GmType::Var);

                emit_call("@@try_hook@@", 2);
                emit_popz();

                if (st.finally_stmt) sc.active_finallies.push_back(st.finally_stmt.get());
                sc.try_depth++;
                bool body_ok = emit_stmt(*st.body_stmt, sc);
                sc.try_depth--;
                if (!body_ok) {
                    if (st.finally_stmt) sc.active_finallies.pop_back();
                    return false;
                }
                emit_call("@@try_unhook@@", 0);
                emit_popz();
                uint32_t skip_catch = emit_branch(GmOp::B);

                if (st.catch_stmt) {
                    patch32_at(catch_off_pos, cur_off());
                    sc.alloc_local(st.catch_var);
                    emit_pop_var(st.catch_var, -7, 20);
                    // Match GM 2024.14: unhook try frame immediately on catch entry!
                    emit_call("@@try_unhook@@", 0);
                    emit_popz();
                    sc.catch_depth++;
                    bool catch_ok = emit_stmt(*st.catch_stmt, sc);
                    sc.catch_depth--;
                    if (!catch_ok) {
                        if (st.finally_stmt) sc.active_finallies.pop_back();
                        return false;
                    }
                    emit_call("@@finish_catch@@", 0);
                    emit_popz();
                }
                patch_branch(skip_catch, cur_off());
                if (st.finally_stmt) {
                    sc.active_finallies.pop_back();
                    patch32_at(fin_off_pos, cur_off());
                    if (!emit_stmt(*st.finally_stmt, sc)) return false;
                    emit_call("@@finish_finally@@", 0);
                    emit_popz();
                }
                return true;
            }

            case Stmt::Kind::Return: {
                int with_cnt = 0;
                for (const auto& lp : sc.loops) if (lp.is_with) with_cnt++;
                bool needs_unwind = (sc.try_depth > 0 || sc.catch_depth > 0 || with_cnt > 0 || !sc.active_finallies.empty());
                if (st.expr) {
                    if (needs_unwind) {
                        std::string rtmp = sc.alloc_temp();
                        if (!emit_expr(*st.expr, sc)) return false;
                        emit_pop_var(rtmp, -7, 20);
                        for (int td = 0; td < sc.try_depth; ++td) { emit_call("@@try_unhook@@", 0); emit_popz(); }
                        for (int cd = 0; cd < sc.catch_depth; ++cd) { emit_call("@@finish_catch@@", 0); emit_popz(); }
                        if (!sc.active_finallies.empty()) {
                            auto saved_fin = sc.active_finallies;
                            sc.active_finallies.clear();
                            for (int fi = (int)saved_fin.size() - 1; fi >= 0; --fi) {
                                if (!emit_stmt(*saved_fin[fi], sc)) { sc.active_finallies = saved_fin; return false; }
                            }
                            sc.active_finallies = saved_fin;
                        }
                        for (int wc = 0; wc < with_cnt; ++wc) emit32(0xBBF00000u); // PopEnv.drop
                        emit_push_var(rtmp, -7, 20);
                        emit32(make_op(GmOp::Ret, GmType::Var, GmType::Double));
                    } else {
                        if (!emit_expr(*st.expr, sc)) return false;
                        emit32(make_op(GmOp::Ret, GmType::Var, GmType::Double));
                    }
                } else {
                    for (int td = 0; td < sc.try_depth; ++td) { emit_call("@@try_unhook@@", 0); emit_popz(); }
                    for (int cd = 0; cd < sc.catch_depth; ++cd) { emit_call("@@finish_catch@@", 0); emit_popz(); }
                    if (!sc.active_finallies.empty()) {
                        auto saved_fin = sc.active_finallies;
                        sc.active_finallies.clear();
                        for (int fi = (int)saved_fin.size() - 1; fi >= 0; --fi) {
                            if (!emit_stmt(*saved_fin[fi], sc)) { sc.active_finallies = saved_fin; return false; }
                        }
                        sc.active_finallies = saved_fin;
                    }
                    for (int wc = 0; wc < with_cnt; ++wc) emit32(0xBBF00000u); // PopEnv.drop
                    emit32(make_op(GmOp::Exit, GmType::Int32, GmType::Double));
                }
                return true;
            }

            case Stmt::Kind::Exit: {
                int with_cnt = 0;
                for (const auto& lp : sc.loops) if (lp.is_with) with_cnt++;
                for (int td = 0; td < sc.try_depth; ++td) { emit_call("@@try_unhook@@", 0); emit_popz(); }
                for (int cd = 0; cd < sc.catch_depth; ++cd) { emit_call("@@finish_catch@@", 0); emit_popz(); }
                if (!sc.active_finallies.empty()) {
                    auto saved_fin = sc.active_finallies;
                    sc.active_finallies.clear();
                    for (int fi = (int)saved_fin.size() - 1; fi >= 0; --fi) {
                        if (!emit_stmt(*saved_fin[fi], sc)) { sc.active_finallies = saved_fin; return false; }
                    }
                    sc.active_finallies = saved_fin;
                }
                for (int wc = 0; wc < with_cnt; ++wc) emit32(0xBBF00000u); // PopEnv.drop
                emit32(make_op(GmOp::Exit, GmType::Int32, GmType::Double));
                return true;
            }

            case Stmt::Kind::Break: {
                if (sc.loops.empty()) return true; // Match GML/UTMT permissiveness for stray break
                const LoopCtx& tgt = sc.loops.back();
                for (int td = tgt.try_depth_at_entry; td < sc.try_depth; ++td) {
                    emit_call("@@try_unhook@@", 0);
                    emit_popz();
                }
                for (int cd = tgt.catch_depth_at_entry; cd < sc.catch_depth; ++cd) {
                    emit_call("@@finish_catch@@", 0);
                    emit_popz();
                }
                if (sc.active_finallies.size() > tgt.finally_depth_at_entry) {
                    auto saved_fin = sc.active_finallies;
                    size_t base_fin = tgt.finally_depth_at_entry;
                    sc.active_finallies.resize(base_fin);
                    for (int fi = (int)saved_fin.size() - 1; fi >= (int)base_fin; --fi) {
                        if (!emit_stmt(*saved_fin[fi], sc)) { sc.active_finallies = saved_fin; return false; }
                    }
                    sc.active_finallies = saved_fin;
                }
                sc.loops.back().break_patches.push_back(emit_branch(GmOp::B));
                return true;
            }

            case Stmt::Kind::Continue:
                for (int i = (int)sc.loops.size() - 1; i >= 0; --i) {
                    if (!sc.loops[i].is_switch) {
                        int base_try = sc.loops[i].try_depth_at_entry;
                        int base_catch = sc.loops[i].catch_depth_at_entry;
                        size_t base_fin = sc.loops[i].finally_depth_at_entry;
                        for (int td = base_try; td < sc.try_depth; ++td) {
                            emit_call("@@try_unhook@@", 0);
                            emit_popz();
                        }
                        for (int cd = base_catch; cd < sc.catch_depth; ++cd) {
                            emit_call("@@finish_catch@@", 0);
                            emit_popz();
                        }
                        if (sc.active_finallies.size() > base_fin) {
                            auto saved_fin = sc.active_finallies;
                            sc.active_finallies.resize(base_fin);
                            for (int fi = (int)saved_fin.size() - 1; fi >= (int)base_fin; --fi) {
                                if (!emit_stmt(*saved_fin[fi], sc)) { sc.active_finallies = saved_fin; return false; }
                            }
                            sc.active_finallies = saved_fin;
                        }
                        sc.loops[i].continue_patches.push_back(emit_branch(GmOp::B));
                        return true;
                    }
                }
                // Match GML/UTMT permissiveness for stray continue (e.g. Custom Songs catch block)
                return true;

            case Stmt::Kind::Throw:
                if (!emit_expr(*st.expr, sc)) return false;
                emit_call("@@throw@@", 1);
                emit_popz();
                return true;
        }
        return false;
    }
};

} // namespace

static bool parse_source(const std::string& source, const AssetLookup& assets,
                         std::vector<StmtPtr>& program, std::string& err,
                         std::unordered_set<std::string>* out_globalvars = nullptr,
                         std::unordered_map<std::string, std::unordered_map<std::string, int64_t>>* out_enums = nullptr) {
    std::vector<Token> toks;
    Lexer lex{source, 0, 1, "", {}};
    if (!lex.lex_all(toks)) {
        err = "Lex error: " + lex.err;
        return false;
    }

    Parser parser{toks, 0, "", assets.enums, {}};
    if (!parser.parse_program(program)) {
        err = "Parse error: " + parser.err;
        return false;
    }
    if (out_globalvars) *out_globalvars = std::move(parser.globalvars);
    if (out_enums) *out_enums = std::move(parser.enums);
    return true;
}

void index_global_declarations(const std::string& source, AssetLookup& assets) {
    std::vector<StmtPtr> program;
    std::string err;
    std::unordered_map<std::string, std::unordered_map<std::string, int64_t>> parsed_enums;
    if (!parse_source(source, assets, program, err, nullptr, &parsed_enums)) return; // compile reports the entry and error
    for (const auto& stmt : program)
        if (stmt->kind == Stmt::Kind::FuncDecl) assets.scripts.emplace(stmt->fn_name, 1);
    for (auto& kv : parsed_enums) {
        auto& dst = assets.enums[kv.first];
        for (const auto& m : kv.second) dst[m.first] = m.second;
    }
}

bool compile_gml_to_vm17(const std::string& source,
                         const CompileOptions& opts,
                         const AssetLookup& assets,
                         CompiledBlob& out,
                         std::string& err) {
    out = CompiledBlob{};
    out.root_name = opts.entry_name;

    std::vector<StmtPtr> program;
    std::unordered_set<std::string> gvars;
    if (!parse_source(source, assets, program, err, &gvars)) return false;
    Emitter em{assets, opts, out, "", 0, {}, std::move(gvars)};
    // Pre-collect top-level named function declarations ONLY for GlobalScript so mutual recursion works
    // without mistaking object-event helper methods for global scripts!
    if (opts.is_global_script) {
        for (const auto& s : program) {
            if (s->kind == Stmt::Kind::FuncDecl) em.local_fn_names.insert(s->fn_name);
        }
    }

    ScopeCtx root_sc;
    root_sc.script_prefix = opts.entry_name;
    root_sc.is_root_scope = true;

    // Hoist top-level `function foo() {}` declarations before executable statements (matches GM 2024 hoisting!)
    for (const auto& s : program) {
        if (s->kind == Stmt::Kind::FuncDecl) {
            if (!em.emit_stmt(*s, root_sc)) {
                err = "Codegen error: " + em.err;
                return false;
            }
        }
    }
    for (const auto& s : program) {
        if (s->kind == Stmt::Kind::FuncDecl) continue;
        if (!em.emit_stmt(*s, root_sc)) {
            err = "Codegen error: " + em.err;
            return false;
        }
    }
    // Always terminate root blob cleanly with Exit
    em.emit32(Emitter::make_op(GmOp::Exit, GmType::Int32, GmType::Double));

    out.root_locals = (uint16_t)root_sc.locals.size();
    out.root_args = 0;
    for (const auto& kv : root_sc.locals) out.local_names.push_back(kv.first);
    return true;
}

} // namespace vstmod
