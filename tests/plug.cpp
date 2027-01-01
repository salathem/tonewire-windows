// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Stands in for the program that plugs in USB devices from the network: writes down what it was asked for, in
// the folder of the test. Then tests/usb.py does the rest.
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int n, char** v) {
    const char* dir = getenv("TONEWIRE_DIR");
    FILE* f = nullptr;
    if (fopen_s(&f, (std::string(dir ? dir : ".") + "\\plug.txt").c_str(), "a")) return 1;
    for (int i = 1; i < n; ++i) fprintf(f, "%s%c", v[i], i + 1 < n ? ' ' : '\n');
    fclose(f);
    return 0;
}
