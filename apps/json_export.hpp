#pragma once
// Escritor de JSON mínimo, sem dependências: objetos, listas, números e textos, na ordem em que são escritos.
//
//   json::Writer w;
//   { auto o = w.object();  w.key("cva") = 12.5;  w.key("t") = std::vector<double>{0, 1}; }
//   w.save("out/x.json");
//
// Números não finitos viram null: JSON não tem NaN.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace json {

class Writer {
public:
    // Fecha o objeto ou a lista ao sair do escopo
    class Scope {
    public:
        Scope(Writer& w, char end) : w_(w), end_(end) {}
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        ~Scope() { w_.out_ += end_, w_.first_ = false; }

    private:
        Writer& w_;
        char end_;
    };
    class Slot {
    public:
        explicit Slot(Writer& w) : w_(w) {}
        template <class T>
        void operator=(const T& v) { w_.put(v); }

    private:
        Writer& w_;
    };

    Scope object() { return open('{', '}'); }
    Scope array() { return open('[', ']'); }
    Slot key(std::string_view k) {
        comma();
        text(k);
        out_ += ':';
        pending_ = true;  // o valor vem colado na chave, sem vírgula
        return Slot(*this);
    }
    template <class T>
    void value(const T& v) { put(v); }

    const std::string& str() const { return out_; }
    void save(const std::string& path) const {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());
        std::ofstream f(p, std::ios::binary);
        f << out_ << '\n';
        f.close();
        if (!f) throw std::runtime_error("nao consegui gravar " + path);
    }

private:
    Scope open(char a, char b) {
        comma();
        out_ += a;
        first_ = true;
        return Scope(*this, b);
    }
    void comma() {
        if (!pending_ && !first_) out_ += ',';
        pending_ = first_ = false;
    }
    template <class T>
    void put(const T& v) {
        if constexpr (std::is_convertible_v<T, std::string_view>) {
            comma(), text(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            comma(), out_ += v ? "true" : "false";
        } else if constexpr (std::is_integral_v<T>) {
            comma(), out_ += std::to_string(v);
        } else if constexpr (std::is_floating_point_v<T>) {
            comma();
            char s[32];
            std::snprintf(s, sizeof s, "%.10g", static_cast<double>(v));
            out_ += std::isfinite(v) ? s : "null";
        } else {
            auto a = array();
            for (const auto& x : v) put(x);
        }
    }
    void text(std::string_view s) {
        out_ += '"';
        for (char c : s) {
            if (c == '"' || c == '\\') {
                out_ += '\\', out_ += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char u[8];
                std::snprintf(u, sizeof u, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out_ += u;
            } else {
                out_ += c;
            }
        }
        out_ += '"';
    }

    std::string out_;
    bool first_ = true, pending_ = false;
};

}  // namespace json
