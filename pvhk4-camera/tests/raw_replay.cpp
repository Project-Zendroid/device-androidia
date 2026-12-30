/*
 * Copyright (C) 2026 The Zendroid Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// B0 host regression replay for the saved BA10/GRBG10 frames. It intentionally
// has no Android dependency: g++ -std=c++17 -O2 -Wall -Wextra -Werror compiles
// it directly, as described in the camera HAL plan.
#include <cstdint>
#include <cstdio>
#include <vector>

struct Rgb10 {
    unsigned r;
    unsigned g;
    unsigned b;
};

template <class Emit>
bool unpack(const uint8_t* p, size_t used, size_t w, size_t h, size_t stride, Emit emit) {
    if (!p || !w || !h || ((w | h) & 1) || w > stride / 2 || h > used / stride) {
        return false;
    }
    auto sample = [](const uint8_t* row, size_t x) -> unsigned {
        return (row[2 * x] | (unsigned(row[2 * x + 1]) << 8)) & 1023u;
    };
    for (size_t y = 0; y < h; y += 2) {
        auto a = p + y * stride;
        auto b = a + stride;
        for (size_t x = 0; x < w; x += 2) {
            unsigned g = (sample(a, x) + sample(b, x + 1) + 1) / 2;
            emit(x / 2, y / 2, Rgb10{sample(a, x + 1), g, sample(b, x)});
        }
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc != 5) {
        return 2;
    }
    size_t w, h, s;
    if (sscanf(argv[2], "%zu", &w) != 1 || sscanf(argv[3], "%zu", &h) != 1 ||
        sscanf(argv[4], "%zu", &s) != 1 || !h || h > 5000 || !s || s > 20000) {
        return 2;
    }
    std::vector<uint8_t> buf(h * s);
    FILE* f = fopen(argv[1], "rb");
    if (!f || fread(buf.data(), 1, buf.size(), f) != buf.size() || fgetc(f) != EOF) {
        return 3;
    }
    fclose(f);
    uint64_t r = 0, g = 0, b = 0;
    size_t n = 0;
    auto add = [&](size_t, size_t, Rgb10 c) {
        r += c.r;
        g += c.g;
        b += c.b;
        ++n;
    };
    if (unpack(buf.data(), buf.size() - 1, w, h, s, add) ||
        !unpack(buf.data(), buf.size(), w, h, s, add) || n != w * h / 4) {
        return 4;
    }
    printf("%s %zu %.2f %.2f %.2f\n", argv[1], n, double(r) / n, double(g) / n, double(b) / n);
    return 0;
}
