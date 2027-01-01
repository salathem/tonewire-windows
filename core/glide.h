// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Fits sound that has a clock of its own to the time line, by making it a few millionths faster or slower.
// Nothing is left out and nothing is repeated, so it never clicks.
#pragma once
#include <cstdint>
#include <vector>

namespace tw {

class Glide {
public:
    explicit Glide(int channels);

    void reset();  // the sound begins anew

    // How far the sound lies from where it should be (seconds, positive: too far ahead), and how much time
    // went by since the last call. Corrects so slowly that nobody can hear it.
    void aim(double error, double seconds);

    // Takes n interleaved samples per channel and appends what comes out of them, interleaved.
    void run(const float* in, int n, std::vector<float>& out);

    double ppm() const { return slow_ * 1e6; }  // positive: the card is faster

    static constexpr int kTaps = 64, kDelay = kTaps / 2;  // it looks so many samples ahead

private:
    int channels_;
    double at_ = 0;  // where the next sample is taken from, counted from the start of old_
    double slow_ = 0, hold_ = 0, error_ = 0;
    double extra_ = 0, age_ = 0;  // how far off it began, seconds since then
    std::vector<float> old_;
};

}  // namespace tw
