// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>

namespace arcturus::engine::input_probe {

// Diagnostic for a scalar varying, in post-viewport coordinates. Inputs are finite binary32
// (binary16 widened exactly). CONSTANT is bitwise. Geometry and AFFINE treat +0 and -0
// as equal. VALID requires two triangles meeting along a diagonal of a strictly convex
// quadrilateral, in either winding.
// Disagreeing copies of a shared corner are valid observations but never affine.
struct Error {
    double corner16 = 0, corner32 = 0, diagonal16 = 0, diagonal32 = 0;
    bool constant = false, affine = false, valid = false;
};

namespace detail {
// A short nonoverlapping expansion, in increasing magnitude. TwoSum keeps the roundoff
// from each addition, FMA the roundoff from each product. Requires round-to-nearest,
// no reassociation. All terms are sums of at most triple products of binary32 values,
// so binary64 covers their full exponent range, including products of subnormals.
struct Sum {
    double v[48]{}; // four oriented areas x six products x two terms
    int count = 0;

    // Cancellation can leave few bits in the leading term. Sum smallest first.
    double estimate() const {
        double s = 0;
        for (int i = 0; i < count; ++i) s += v[i];
        return s;
    }

    void add(double x) {
        int n = 0;
        for (int i = 0; i < count; ++i) {
            const double y = v[i], s = x + y, b = s - x;
            const double low = (x - (s - b)) + (y - b);
            if (low != 0) v[n++] = low;
            x = s;
        }
        if (x != 0) v[n++] = x;
        count = n;
    }

    void scaled(const Sum& area, double value) {
        for (int i = 0; i < area.count; ++i) {
            const double a = area.v[i], p = a * value;
            add(std::fma(a, value, -p));
            add(p);
        }
    }
};

inline Sum area(const float* a, const float* b, const float* c) {
    Sum s;
    auto edge = [&](const float* p, const float* q) {
        s.add(double(p[0]) * q[1]);
        s.add(-double(p[1]) * q[0]);
    };
    edge(a, b);
    edge(b, c);
    edge(c, a);
    return s;
}

inline int bin(double x) { return x == 0 ? -126 : std::ilogb(x); }

// Keep the reference in its actual bin even when rounding a ratio near a power of two.
inline int bin(const Sum& num, const Sum& den) {
    if (!num.count) return -126;
    const double ratio = num.estimate() / den.estimate();
    const int e = bin(ratio);
    auto below = [&](int k) {
        Sum delta = num;
        const double scale = std::copysign(std::ldexp(1., k), -ratio);
        for (int i = 0; i < den.count; ++i) delta.add(scale * den.v[i]);
        return delta.estimate() * num.estimate() < 0;
    };
    return e - int(below(e)) + int(!below(e + 1));
}

// Absolute error in units of the spacing at the reference. Preserve fractions of a
// ULP. Zero/subnormals use the smallest spacing, out-of-range half values the largest.
inline void record(double error, int e, double& half, double& single) {
    half = std::max(half, std::ldexp(error, 10 - std::clamp(e, -14, 15)));
    single = std::max(single, std::ldexp(error, 23 - std::clamp(e, -126, 127)));
}
} // namespace detail

// CORNER compares the first triangle's plane to each of the six supplied samples,
// using that sample's ULP. DIAGONAL compares both copies of AC to BD at their
// intersection (midpoint for a parallelogram), using the first AC's interpolated
// ULP. Both report maxima. Exact real predicates, binary64 error estimates. No
// emulation of hardware coefficient rounding, perspective or fragment coverage.
inline Error measure(const float xy[6][2], const float value[6]) {
    Error out;
    if (!xy || !value) return out;
    auto same = [&](int i, int j) { return xy[i][0] == xy[j][0] && xy[i][1] == xy[j][1]; };
    int mate[6] = {-1, -1, -1, -1, -1, -1};
    int shared = 0;
    for (int i = 0; i < 6; ++i) {
        if (!std::isfinite(xy[i][0]) || !std::isfinite(xy[i][1]) || !std::isfinite(value[i])) return out;
        for (int j = 0; j < i; ++j) if (same(i, j)) {
            if (i / 3 == j / 3) return out;
            mate[i] = j;
            mate[j] = i;
            ++shared;
        }
    }
    if (shared != 2) return out;
    int b = 0, d = 3;
    while (mate[b] >= 0) ++b;
    while (mate[d] >= 0) ++d;
    const int a = (b + 1) % 3, c = (b + 2) % 3;
    const auto wa = detail::area(xy[b], xy[c], xy[d]), wb = detail::area(xy[c], xy[d], xy[a]);
    const auto wc = detail::area(xy[d], xy[a], xy[b]), wd = detail::area(xy[a], xy[b], xy[c]);
    if (wa.estimate() * wb.estimate() <= 0 || wa.estimate() * wc.estimate() <= 0 || wa.estimate() * wd.estimate() <= 0) return out;
    out.valid = true;
    out.constant = true;
    for (int i = 1; i < 6; ++i) if (std::memcmp(value + i, value, sizeof(float))) out.constant = false;

    // Opposite triangle areas are barycentric weights at the crossing:
    // wa*A + wc*C == wb*B + wd*D, wa+wc == wb+wd. For scalar values the
    // residual divided by wd is also the extrapolation error at D.
    detail::Sum den = wa;
    for (int i = 0; i < wc.count; ++i) den.add(wc.v[i]);
    auto ac = [&](int i, int j) {
        detail::Sum s;
        s.scaled(wa, value[i]);
        s.scaled(wc, value[j]);
        return s;
    };
    auto residual = [&](detail::Sum s) {
        s.scaled(wb, -double(value[b]));
        s.scaled(wd, -double(value[d]));
        return s;
    };
    const auto ref = ac(a, c);
    const auto delta = residual(ref);
    const bool agree = value[a] == value[mate[a]] && value[c] == value[mate[c]];
    out.affine = agree && delta.count == 0;
    if (out.affine) return out;

    // A, B and C are exact by construction. Test D and both duplicate samples.
    const double r = delta.estimate();
    detail::record(std::abs(r / wd.estimate()), detail::bin(value[d]), out.corner16, out.corner32);
    for (int i : {a, c})
        detail::record(std::abs(double(value[i]) - value[mate[i]]), detail::bin(value[mate[i]]), out.corner16, out.corner32);
    const double other = agree ? r : residual(ac(mate[a], mate[c])).estimate();
    const double error = std::max(std::abs(r), std::abs(other)) / std::abs(den.estimate());
    detail::record(error, detail::bin(ref, den), out.diagonal16, out.diagonal32);
    return out;
}

} // namespace arcturus::engine::input_probe
