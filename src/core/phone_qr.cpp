#include "core/phone_qr.hpp"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>

namespace mma::core {
namespace {

constexpr int side = 37;
constexpr int dataBytes = 43;
constexpr int parityBytes = 24;
using Row = std::array<int, side>;
using Grid = std::array<Row, side>;
using Codewords = std::array<int, 2 * (dataBytes + parityBytes)>;

// QR Reed–Solomon arithmetic in GF(256), primitive polynomial x^8+x^4+x^3+x^2+1.
int multiply(int a, int b) {
    int product = 0;
    while (b) {
        if (b & 1) product ^= a;
        b >>= 1;
        a <<= 1;
        if (a & 256) a ^= 0x11d;
    }
    return product;
}

Codewords encode(const QByteArray& url) {
    // Byte mode and 8-bit byte count. The four-bit terminator fills the last nibble.
    const int length = static_cast<int>(url.size());
    std::array<int, 2 * dataBytes> payload{};
    payload[0] = 0x40 | (length >> 4);
    payload[1] = (length & 15) << 4;
    for (int i = 0; i < length; ++i) {
        const auto byte = static_cast<uchar>(url.at(i));
        payload[i + 1] |= byte >> 4;
        payload[i + 2] = (byte & 15) << 4;
    }
    for (int i = length + 2; i < 2 * dataBytes; ++i)
        payload[i] = (i - length) % 2 == 0 ? 0xec : 0x11;

    std::array<int, parityBytes + 1> generator{1};
    int root = 1;
    for (int i = 1; i <= parityBytes; ++i) {
        for (int j = i; j > 0; --j) generator[j] ^= multiply(generator[j - 1], root);
        root = multiply(root, 2);
    }

    // Version 5-M has two equal blocks. Interleave data first, then parity.
    Codewords out{};
    for (int block = 0; block < 2; ++block) {
        std::array<int, dataBytes + parityBytes> remainder{};
        for (int i = 0; i < dataBytes; ++i)
            out[2 * i + block] = remainder[i] = payload[block * dataBytes + i];
        for (int i = 0; i < dataBytes; ++i) {
            const int factor = remainder[i];
            for (int j = 1; j <= parityBytes; ++j)
                remainder[i + j] ^= multiply(generator[j], factor);
        }
        for (int i = dataBytes; i < dataBytes + parityBytes; ++i) out[2 * i + block] = remainder[i];
    }
    return out;
}

bool masked(int mask, int x, int y) {
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

Grid matrix(const Codewords& bytes, int mask) {
    Grid grid;
    for (auto& row : grid) row.fill(-1);
    const auto finder = [&](int cx, int cy) {
        for (int y = std::max(0, cy - 4); y <= std::min(side - 1, cy + 4); ++y)
            for (int x = std::max(0, cx - 4); x <= std::min(side - 1, cx + 4); ++x) {
                const int r = std::max(std::abs(x - cx), std::abs(y - cy));
                grid[y][x] = r == 3 || r <= 1;
            }
    };
    finder(3, 3);
    finder(side - 4, 3);
    finder(3, side - 4);
    for (int i = 8; i < side - 8; ++i) grid[6][i] = grid[i][6] = i % 2 == 0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
            grid[30 + y][30 + x] = std::max(std::abs(x), std::abs(y)) != 1;
    grid[side - 8][8] = 1;

    // Format bits: level M (00), mask, BCH(15,5), fixed XOR pattern.
    int parity = mask << 10;
    for (int i = 14; i >= 10; --i)
        if (parity & (1 << i)) parity ^= 0x537 << (i - 10);
    const int format = ((mask << 10) | parity) ^ 0x5412;
    for (int i = 0; i < 15; ++i) {
        const int value = (format >> i) & 1;
        if (i < 8) {
            grid[i < 6 ? i : i + 1][8] = value;
            grid[8][side - 1 - i] = value;
        } else {
            grid[8][i == 8 ? 7 : 14 - i] = value;
            grid[side - 15 + i][8] = value;
        }
    }

    int bit = 0;
    bool upward = true;
    for (int right = side - 1; right > 0; right -= 2) {
        if (right == 6) --right;  // skip vertical timing pattern
        for (int row = 0; row < side; ++row) {
            const int y = upward ? side - 1 - row : row;
            for (int x = right; x >= right - 1; --x) {
                if (grid[y][x] != -1) continue;
                const int value = bit < static_cast<int>(bytes.size()) * 8
                    ? (bytes[bit / 8] >> (7 - bit % 8)) & 1 : 0;
                grid[y][x] = value ^ static_cast<int>(masked(mask, x, y));
                ++bit;
            }
        }
        upward = !upward;
    }
    return grid;
}

int penalty(const Grid& grid) {
    int score = 0;
    int dark = 0;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            dark += grid[y][x];
            if (x && y && grid[y][x] == grid[y][x - 1] && grid[y][x] == grid[y - 1][x] &&
                grid[y][x] == grid[y - 1][x - 1]) score += 3;
        }
        for (bool vertical : {false, true}) {
            int run = 0, prev = -1, pattern = 0;
            for (int i = 0; i < side; ++i) {
                const int cell = vertical ? grid[i][y] : grid[y][i];
                run = cell == prev ? run + 1 : 1;
                prev = cell;
                if (run >= 5) score += run == 5 ? 3 : 1;
                pattern = ((pattern << 1) | cell) & 0x7ff;
                if (i >= 10 && (pattern == 0x05d || pattern == 0x5d0)) score += 40;
            }
        }
    }
    return score + 10 * (std::abs(20 * dark - 10 * side * side) / (side * side));
}

}  // namespace

QImage phoneQr(const QByteArray& url) {
    if (url.isEmpty() || url.size() > 84) return {};
    const auto bytes = encode(url);
    Grid best{};
    int lowest = std::numeric_limits<int>::max();
    for (int mask = 0; mask < 8; ++mask) {
        const auto candidate = matrix(bytes, mask);
        const int score = penalty(candidate);
        if (score < lowest) {
            lowest = score;
            best = candidate;
        }
    }
    constexpr int scale = 6, border = 4, width = (side + 2 * border) * scale;
    QImage image(width, width, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            if (best[y][x]) painter.fillRect((x + border) * scale, (y + border) * scale, scale, scale, Qt::black);
    painter.end();
    return image;
}

}  // namespace mma::core
