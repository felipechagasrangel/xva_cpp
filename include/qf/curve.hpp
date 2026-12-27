#pragma once
// Curva de juros zero, capitalização contínua, interpolação linear na taxa
// zero e extrapolação flat.  df(t) = exp(-z(t) * t).
//
// Templated em T: com T = aad::Number, cada taxa zero dos vértices é uma
// entrada do AAD, e o resultado traz o "delta por vértice" (bucket delta).

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "aad/number.hpp"

namespace qf {

template <class T>
class ZeroCurve {
public:
    ZeroCurve(std::vector<double> pillars, std::vector<T> zeros)
        : t_(std::move(pillars)), z_(std::move(zeros)) {
        if (t_.empty() || t_.size() != z_.size())
            throw std::invalid_argument("ZeroCurve: vertices e taxas com tamanhos diferentes");
    }

    T zero(double t) const {
        if (t <= t_.front()) return z_.front();
        if (t >= t_.back()) return z_.back();
        const std::size_t i =
            static_cast<std::size_t>(std::upper_bound(t_.begin(), t_.end(), t) - t_.begin());
        const double w = (t - t_[i - 1]) / (t_[i] - t_[i - 1]);
        return z_[i - 1] * (1.0 - w) + z_[i] * w;
    }

    T df(double t) const {
        if (t <= 0.0) return T(1.0);
        return aad::exp(-(zero(t) * t));
    }

    const std::vector<double>& pillars() const { return t_; }
    std::vector<T>& zeros() { return z_; }
    const std::vector<T>& zeros() const { return z_; }

private:
    std::vector<double> t_;
    std::vector<T> z_;
};

}  // namespace qf
