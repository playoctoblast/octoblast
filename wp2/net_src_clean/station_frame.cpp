// station_frame.cpp -- the MP frame codec of the clean station (design notes, not public).
//
// A frame is a run of items, each `u16 header, data, [u16 sequence number for ports 8..15], [u16 destination bitmap
// when header bit 12 is set]`; header = bit 12 | port << 8 | data length in u16 units (0 = 512 bytes). It is the layout
// our own party.cpp reads and writes. An empty parent frame is the single u16 0.
#include "station.h"

namespace blt2_clean {

uint16_t frame_header(const FrameItem& it) {
    const size_t half = (it.data.size() + 1) / 2;
    return uint16_t((it.has_dest ? 0x1000 : 0) | ((it.port & 0xF) << 8) | (half >= 256 ? 0 : half));
}

void frame_put(std::vector<uint8_t>& out, const FrameItem& it) {
    const uint16_t h = frame_header(it);
    out.push_back(uint8_t(h));
    out.push_back(uint8_t(h >> 8));
    out.insert(out.end(), it.data.begin(), it.data.end());
    if (it.data.size() & 1) out.push_back(0);
    if (it.port & 8) {
        out.push_back(uint8_t(it.seq));
        out.push_back(uint8_t(it.seq >> 8));
    }
    if (it.has_dest) {
        out.push_back(uint8_t(it.dest));
        out.push_back(uint8_t(it.dest >> 8));
    }
}

bool frame_parse(const std::vector<uint8_t>& f, std::vector<FrameItem>* items) {
    items->clear();
    size_t pos = 0;
    if (f.size() == 2 && f[0] == 0 && f[1] == 0) return true;
    while (pos < f.size()) {
        if (pos + 2 > f.size()) return false;
        const uint16_t h = uint16_t(f[pos] | (f[pos + 1] << 8));
        pos += 2;
        FrameItem it;
        size_t len = size_t(h & 0xFF) * 2;
        if (len == 0) len = 512;
        it.port = uint8_t((h >> 8) & 0xF);
        it.has_dest = (h & 0x1000) != 0;
        const size_t need = len + ((it.port & 8) ? 2 : 0) + (it.has_dest ? 2 : 0);
        if (pos + need > f.size()) return false;
        it.data.assign(f.begin() + long(pos), f.begin() + long(pos + len));
        pos += len;
        if (it.port & 8) {
            it.seq = uint16_t(f[pos] | (f[pos + 1] << 8));
            pos += 2;
        }
        if (it.has_dest) {
            it.dest = uint16_t(f[pos] | (f[pos + 1] << 8));
            pos += 2;
        }
        items->push_back(std::move(it));
    }
    return true;
}

}  // namespace blt2_clean
