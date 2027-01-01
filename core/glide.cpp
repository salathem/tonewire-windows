// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "glide.h"
#include <algorithm>
#include <cmath>

namespace tw {

constexpr int kPhases = 512;
constexpr double kMost = 0.001;  // 1000 ppm: no clock of a sound card is that far off
constexpr double kTime = 10;     // seconds: how slowly it corrects
constexpr double kCalm = 1;      // seconds over which the error is averaged, as Windows delivers unevenly
constexpr double kAway = 2e-4;   // how fast it goes from where it began to the right place: 1 ms in 5 s

// A sinc with a Kaiser window, for each of 512 places between two samples.
static const std::vector<float>& table() {
    static const std::vector<float> t = [] {
        const double pi = 3.14159265358979323846, beta = 10;
        auto bessel = [](double x) {
            double sum = 1, part = 1;
            for (int k = 1; k < 60; ++k) {
                part *= x / (2 * k) * (x / (2 * k));
                sum += part;
            }
            return sum;
        };
        std::vector<float> v((size_t)(kPhases + 1) * Glide::kTaps);
        for (int p = 0; p <= kPhases; ++p) {
            double sum = 0;
            std::vector<double> row((size_t)Glide::kTaps);
            for (int i = 0; i < Glide::kTaps; ++i) {
                const double x = i - (Glide::kDelay - 1) - (double)p / kPhases, y = x / Glide::kDelay;
                const double window =
                    std::fabs(y) >= 1 ? 0 : bessel(beta * std::sqrt(1 - y * y)) / bessel(beta);
                row[(size_t)i] = (std::fabs(x) < 1e-12 ? 1 : std::sin(pi * x) / (pi * x)) * window;
                sum += row[(size_t)i];
            }
            for (int i = 0; i < Glide::kTaps; ++i)
                v[(size_t)p * Glide::kTaps + (size_t)i] = (float)(row[(size_t)i] / sum);
        }
        return v;
    }();
    return t;
}

Glide::Glide(int channels) : channels_(channels) { reset(); }

void Glide::reset() {
    old_.assign((size_t)(kDelay - 1) * channels_, 0.f);
    at_ = 0;
    age_ = error_ = extra_ = 0;  // the rate that was found stays: the card is the same
    slow_ = hold_;
}

void Glide::aim(double error, double seconds) {
    seconds = std::clamp(seconds, 1e-4, 1.0);
    const double part = std::min(1.0, seconds / kCalm);
    if (age_ < kCalm) {  // where did it begin?
        extra_ += (error - extra_) * seconds / (age_ += seconds);
        return;
    }
    // The way from there to the right place is known, so it is not mistaken for a clock that is off.
    const double way = std::clamp(extra_, -kAway * seconds, kAway * seconds);
    extra_ -= way;
    error_ += (error - extra_ - error_) * part;
    hold_ = std::clamp(hold_ + error_ * seconds / (4 * kTime * kTime), -kMost, kMost);
    slow_ = std::clamp(hold_ + error_ / kTime + way / seconds, -kMost, kMost);
}

void Glide::run(const float* in, int n, std::vector<float>& out) {
    const std::vector<float>& t = table();
    old_.insert(old_.end(), in, in + (size_t)n * channels_);
    const int have = (int)(old_.size() / channels_);
    const double step = 1 + slow_;  // too far ahead: take more, give less
    for (;; at_ += step) {
        const int i = (int)at_;
        if (i + kTaps > have) break;
        const double place = (at_ - i) * kPhases;
        const int p = (int)place;
        const float part = (float)(place - p);
        const float *a = t.data() + (size_t)p * kTaps, *b = a + kTaps;
        const float* x = old_.data() + (size_t)i * channels_;
        for (int c = 0; c < channels_; ++c) {
            float one = 0, two = 0;
            for (int k = 0; k < kTaps; ++k) {
                const float v = x[k * channels_ + c];
                one += v * a[k];
                two += v * b[k];
            }
            out.push_back(one + (two - one) * part);
        }
    }
    const int done = std::min((int)at_, have);
    old_.erase(old_.begin(), old_.begin() + (size_t)done * channels_);
    at_ -= done;
}

}  // namespace tw
