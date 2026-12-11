#pragma once
#include <cctype>
#include <string_view>

namespace ui::syntax {
using View = std::string_view;
enum class Language { plain, python, c, javascript, json, shell };
enum class Token { plain, keyword, string, number, comment, punctuation };
inline bool contains(View words, View key) {
    if (key.empty()) return false;
    size_t i=0;
    while ((i=words.find(key,i))!=View::npos) {
        if ((!i || words[i-1]==' ') && (i+key.size()==words.size() || words[i+key.size()]==' ')) return true;
        ++i;
    }
    return false;
}
inline Language language(View name) {
    if (contains("python py",name)) return Language::python;
    if (contains("c cpp c++ h hpp",name)) return Language::c;
    if (contains("js javascript jsx ts typescript tsx",name)) return Language::javascript;
    if (name=="json") return Language::json;
    if (contains("sh bash zsh shell powershell ps1",name)) return Language::shell;
    return Language::plain;
}
inline bool identifier(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c=='_' || static_cast<unsigned char>(c)>=128; }
struct Lexer {
    Language lang;
    bool block_comment=false;
    template<class Emit> void line(View s, Emit emit) {
        if (lang==Language::plain) { emit(s,Token::plain); return; }
        const bool slash=lang==Language::c || lang==Language::javascript;
        for (size_t i=0;i<s.size();) {
            const size_t start=i;
            const char c=s[i++];
            Token type=Token::plain;
            if (block_comment || (slash && s.substr(start,2)=="/*")) {
                auto end=s.find("*/",block_comment ? start : i+1);
                block_comment=end==View::npos; i=block_comment ? s.size() : end+2;
                type=Token::comment;
            } else if ((slash && s.substr(start,2)=="//") ||
                       ((lang==Language::python || lang==Language::shell) && c=='#')) {
                i=s.size(); type=Token::comment;
            } else if (c=='"' || (lang!=Language::json && c=='\'') || (lang==Language::javascript && c=='`')) {
                while (i<s.size()) {
                    char next=s[i++];
                    if (next=='\\' && i<s.size()) ++i;
                    else if (next==c) break;
                }
                type=Token::string;
            } else if (std::isdigit(static_cast<unsigned char>(c))) {
                while (i<s.size() && (identifier(s[i]) || s[i]=='.')) ++i;
                type=Token::number;
            } else if (identifier(c)) {
                while (i<s.size() && identifier(s[i])) ++i;
                constexpr View words="and as async await bool break case catch char class const constexpr continue "
                    "def default do done double elif else enum except export False false fi finally float for from "
                    "function if import in int interface let long namespace new None null nullptr or pass private "
                    "public raise return static string struct switch template then throw True true try type using "
                    "var void while with yield auto echo local esac foreach param";
                if (contains(words,s.substr(start,i-start))) type=Token::keyword;
            } else if (std::ispunct(static_cast<unsigned char>(c))) type=Token::punctuation;
            else while (i<s.size() && (s[i]==' ' || s[i]=='\t')) ++i;
            emit(s.substr(start,i-start),type);
        }
    }
};
}
