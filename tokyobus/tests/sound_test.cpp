// SPU2 and SSD tests (no game data): ADPCM against a separately written reference, envelope curves, the
// interpolation table, a rendered voice with loop flags, PCM input, and the SSD server against a fake disc.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <chrono>
#include <thread>
#include <utility>

#include "pause.hpp"
#include "sound_output.hpp"
#include "sound_pcm.hpp"
#include "sound_snd2.hpp"
#include "sound_ssd.hpp"
#include "sound_stm.hpp"
#include "spu2.hpp"
#include "synth_hd.hpp"
#include "synth_sq.hpp"

using namespace tokyobus::sound;

static int failures = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
            ++failures;                                                \
        }                                                              \
    } while (0)

// Reference decoder written from the format's description, in floating point then rounded the hardware's way.
static void reference_decode(const uint8_t* b, int16_t* out, double& h1, double& h2) {
    static const double f[5][2] = {{0, 0}, {60 / 64.0, 0}, {115 / 64.0, -52 / 64.0}, {98 / 64.0, -55 / 64.0}, {122 / 64.0, -60 / 64.0}};
    int shift = b[0] & 15;
    if (shift > 12) shift = 9;
    const int filt = std::min(b[0] >> 4, 4);
    for (int i = 0; i < 28; ++i) {
        int n = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        if (n >= 8) n -= 16;
        const double raw = std::floor(n * 4096.0 / (1 << shift));
        const double pred = std::floor((h1 * f[filt][0] * 64 + h2 * f[filt][1] * 64 + 32) / 64);
        double s = std::clamp(raw + pred, -32768.0, 32767.0);
        h2 = h1, h1 = s;
        out[i] = static_cast<int16_t>(s);
    }
}

static void test_adpcm() {
    uint32_t seed = 1;
    int32_t hist[2] = {0, 0};
    double h1 = 0, h2 = 0;
    for (int blk = 0; blk < 2000; ++blk) {
        uint8_t b[16];
        for (auto& x : b) x = static_cast<uint8_t>((seed = seed * 1103515245 + 12345) >> 16);
        b[0] = static_cast<uint8_t>((b[0] % 5) << 4 | (b[0] & 15));
        int16_t a[28], r[28];
        decode_adpcm_block(b, a, hist);
        reference_decode(b, r, h1, h2);
        CHECK(std::memcmp(a, r, sizeof a) == 0);
        if (std::memcmp(a, r, sizeof a)) break;
    }
}

static void test_gauss() {
    const auto& g = gauss_table();
    for (int p = 0; p < 256; ++p) CHECK(g[255 - p] + g[511 - p] + g[256 + p] + g[p] == 32767);
    for (int j = 1; j < 512; ++j) CHECK(g[j] >= g[j - 1] - 1);  // rises towards the nearest tap
}

static void test_envelope() {
    // Attack rate 0 linear: +0x3800 per sample -> full in 3 samples; then decay to sustain level 7 (0x4000).
    Adsr a;
    a.key_on();
    int n = 0;
    while (a.phase() == Adsr::Phase::attack && n < 100) a.tick(0x0007 | (0 << 8) | (0 << 4), 0x1fc0), ++n;
    CHECK(n == 3);
    while (a.phase() == Adsr::Phase::decay && n < 100000) a.tick(0x0007 | (5 << 4), 0x1fc0), ++n;
    CHECK(a.phase() == Adsr::Phase::sustain);
    CHECK(a.level() <= 0x4000 && a.level() > 0x3c00);
    // Sustain rate 0x7f: holds.
    const int32_t held = a.level();
    for (int i = 0; i < 1000; ++i) a.tick(0x0007, 0x1fc0);
    CHECK(a.level() == held);
    // Release linear rate 10<<2: shift 10, step -8<<1 per sample.
    a.key_off();
    a.tick(0x0007, 0x1fc0 | 10);
    CHECK(a.level() == held - 16);
    int k = 1;
    while (a.phase() != Adsr::Phase::off && k < 100000) a.tick(0x0007, 0x1fc0 | 10), ++k;
    CHECK(a.phase() == Adsr::Phase::off);
    CHECK(std::abs(k - held / 16) <= 1);
    // Slow rates are timed by cycles.
    CHECK(envelope_step(60, false, false, 0).cycles == 1u << 4);
    CHECK(envelope_step(60, false, false, 0).step == 7);
    CHECK(envelope_step(60, false, true, 0x7000).cycles == 4u << 4);
    CHECK(envelope_step(40, true, true, 0x4000).step == (-8 * 2) * 0x4000 >> 15);
}

// A looping square-ish VAG at 0x1000: one non-looping intro block, then two blocks looping.
static void test_voice() {
    Spu2 spu;
    std::vector<uint8_t> vag(48, 0);
    for (int b = 0; b < 3; ++b) {
        vag[b * 16] = 0x00 | 4;  // filter 0, shift 4
        for (int i = 2; i < 16; ++i) vag[b * 16 + i] = 0x77;  // +7 nibbles: 7<<12>>4 = 0x700
    }
    vag[16 + 1] = kLoopStart;
    vag[32 + 1] = kLoopEnd | kLoopRepeat;
    spu.write_ram(0x1000, vag);
    spu.set_param(0x0980 | 1, 0x3fff);
    spu.set_param(0x0a80 | 1, 0x3fff);
    spu.set_param(0x0980, 0x3fff);
    spu.set_param(0x0a80, 0x3fff);
    spu.set_param(0, 0x3fff);
    spu.set_param(0x100, 0x3fff);
    spu.set_param(0x200, 0x1000);
    spu.set_addr(0x2040, 0x1000);
    spu.set_switch(0x1500, 1);
    std::vector<int16_t> out(2 * 4800);
    spu.render(out.data(), 4800);
    CHECK(spu.voice_on(0, 0));
    CHECK(spu.get_switch(0x1700) & 1);       // passed a loop end
    CHECK(spu.get_addr(0x2140) == 0x1010);  // loop start from the flag
    // Steady output: 0x700 * gain chain (envelope 0x7fff, voice 0x7ffe, two master volumes, core 1's external input).
    const int16_t last = out[2 * 4799];
    if (!(last > 0x600 && last <= 0x700)) std::printf("voice level %d\n", last);
    CHECK(last > 0x600 && last <= 0x700);
    CHECK(out[2 * 4799 + 1] == last);
    // Key off with release rate 0 (fastest): silent soon after.
    spu.set_param(0x400, 0x1fc0);
    spu.set_switch(0x1600, 1);
    spu.render(out.data(), 4800);
    CHECK(!spu.voice_on(0, 0));
    CHECK(out[2 * 4799] == 0);
    // A non-looping end stops the voice.
    vag[32 + 1] = kLoopEnd;
    spu.write_ram(0x1000, vag);
    spu.set_switch(0x1500, 1);
    spu.render(out.data(), 200);
    CHECK(!spu.voice_on(0, 0));
}

static std::vector<uint8_t> fake_libsd();

// The pitch step's top is 0x4000 (four samples an output): PITCH 0xffff moves exactly 280 samples (ten blocks) in 70
// outputs. Capped at 0x3fff it fell a sample short (nine blocks and 27 samples).
static void test_pitch_cap() {
    Spu2 spu;
    spu.set_param(0x200, 0xffff);
    spu.set_addr(0x2040, 0x1000);
    spu.set_switch(0x1500, 1);
    std::vector<int16_t> out(2 * 70);
    spu.render(out.data(), 70);
    CHECK(spu.voice_on(0, 0));
    CHECK(spu.get_addr(0x2240) == 0x1000 + 10 * 16);
}

// Key on and key off latched for the same sample: a key off written after the key on still releases the voice
// (it was dropped: the note held for ever); a key on after a key off restarts it.
static void test_key_order() {
    uint8_t blk[16] = {0x04, kLoopStart | kLoopEnd | kLoopRepeat, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77};
    std::vector<int16_t> out(2 * 960);
    {
        Spu2 spu;
        spu.write_ram(0x1000, blk);
        spu.set_param(0x200, 0x1000), spu.set_param(0x400, 0x1fc0);  // sustain held, release at the fastest
        spu.set_addr(0x2040, 0x1000);
        spu.set_switch(0x1500, 1), spu.set_switch(0x1600, 1);
        spu.render(out.data(), 960);
        CHECK(!spu.voice_on(0, 0));
    }
    {
        Spu2 spu;
        spu.write_ram(0x1000, blk);
        spu.set_param(0x200, 0x1000), spu.set_param(0x400, 0x1fc0);
        spu.set_addr(0x2040, 0x1000);
        spu.set_switch(0x1600, 1), spu.set_switch(0x1500, 1);
        spu.render(out.data(), 960);
        CHECK(spu.voice_on(0, 0));
    }
}

// ESA set past EEA: no work area. EEA + 1 - ESA wrapped to almost 4 Gi words and the reverb wrote over sound memory.
static void test_reverb_area() {
    Spu2 spu;
    const auto img = fake_libsd();
    Spu2::EffectPresets p;
    CHECK(find_effect_presets(img, p));
    spu.set_effect_presets(p);
    spu.set_addr(Spu2::kEea << 8 | 0, 0x1ffff);
    spu.set_effect_attr(0, 5, 0x3fff, 0x3fff, 0, 0);
    spu.set_core_attr(Spu2::kEffectEnable << 1 | 0, 1);
    spu.set_addr(Spu2::kEsa << 8 | 0, 0x30000);
    const std::vector<uint8_t> pattern(Spu2::kRamBytes, 0x55);
    spu.write_ram(0, pattern);
    std::vector<int16_t> out(2 * 2000);
    spu.render(out.data(), 2000);
    CHECK(std::equal(spu.ram().begin(), spu.ram().end(), pattern.begin()));
}

static void test_input() {
    Spu2 spu;
    spu.set_param(0x0980 | 1, 0x3fff);
    spu.set_param(0x0a80 | 1, 0x3fff);
    spu.set_param(0x0f80 | 1, 0x7fff);
    spu.set_param(0x1080 | 1, 0x7fff);
    std::vector<int16_t> in(2 * 100);
    for (int i = 0; i < 100; ++i) in[2 * i] = 1000, in[2 * i + 1] = -1000;
    CHECK(spu.input_push(1, in.data(), 100) == 100);
    std::vector<int16_t> out(2 * 120);
    spu.render(out.data(), 120);
    CHECK(std::abs(out[0] - 999) <= 2 && std::abs(out[1] + 999) <= 2);
    CHECK(out[2 * 110] == 0);
}

// The core's mix: sceSdInit's MMIX (0xff0 / 0xffc), its nibbles (voices 11-8, data input 7-4, external input 3-0; dry
// left, dry right, effect left, effect right from the top), and the voice sums saturated to 16 bits per core before
// the external input is added. Core 1: two voices of +28672 (60000 together); core 0: one of +28672 at an inverted
// volume (0x4001), its output core 1's external input.
static void test_core_mix() {
    std::vector<int16_t> out(2 * 4800);
    auto setup = [](Spu2& spu) {
        uint8_t blk[16] = {0x00, kLoopStart | kLoopEnd | kLoopRepeat};  // filter 0, shift 0: 7 << 12 = 0x7000
        for (int i = 2; i < 16; ++i) blk[i] = 0x77;
        spu.write_ram(0x1000, blk);
        for (unsigned core = 0; core < 2; ++core) {
            spu.set_param(static_cast<uint16_t>(0x0980 | core), 0x3fff), spu.set_param(static_cast<uint16_t>(0x0a80 | core), 0x3fff);
            for (unsigned v = 0; v < (core ? 2u : 1u); ++v) {
                const auto id = static_cast<uint16_t>(v << 1 | core);
                const uint16_t vol = core ? 0x3fff : 0x4001;
                spu.set_param(id, vol), spu.set_param(static_cast<uint16_t>(0x100 | id), vol);
                spu.set_param(static_cast<uint16_t>(0x200 | id), 0x1000);
                spu.set_addr(static_cast<uint16_t>(0x2000 | id), 0x1000);
            }
            spu.set_switch(static_cast<uint16_t>(0x1500 | core), core ? 3u : 1u);
        }
    };
    {
        Spu2 spu;
        CHECK(spu.get_param(0x0800) == 0x0ff0 && spu.get_param(0x0801) == 0x0ffc);
        CHECK(spu.get_switch(0x1900) == 0xffffff && spu.get_switch(0x1b01) == 0xffffff);  // VMIXEL / VMIXER on
        setup(spu);
        spu.render(out.data(), 4800);
        // 32767 (the voices' sum, saturated) - 28670 (core 0): about 4097. Unsaturated it was 60000 - 28670, at the top.
        const int l = out[2 * 4799], r = out[2 * 4799 + 1];
        if (!(l > 4000 && l < 4200)) std::printf("core mix %d %d\n", l, r);
        CHECK(l > 4000 && l < 4200 && r == l);
        // Bit 11 off: core 1's voices off the left (they were bit 3, the external input's).
        spu.set_param(0x0801, 0x07fc);
        spu.render(out.data(), 64);
        CHECK(out[2 * 63] < -28000 && out[2 * 63 + 1] > 4000 && out[2 * 63 + 1] < 4200);
        // Bit 3 off: core 0's output off the left.
        spu.set_param(0x0801, 0x0ff4);
        spu.render(out.data(), 64);
        CHECK(out[2 * 63] > 32000 && out[2 * 63 + 1] > 4000 && out[2 * 63 + 1] < 4200);
    }
}

// Noise: each core's own generator, stepped once a sample by its own core's noise clock. Clock 0x30 (shift 12, step 4)
// moves the LFSR every 32 / 4 = 8 samples; core 1's faster clock and its own ticks must not move core 0's.
static void test_noise() {
    Spu2 spu;
    spu.set_param(0x0980 | 1, 0x3fff);
    spu.set_param(0x0a80 | 1, 0x3fff);
    spu.set_param(0x0980, 0x3fff);
    spu.set_param(0x0a80, 0x3fff);
    spu.set_param(0, 0x3fff);
    spu.set_param(0x100, 0x3fff);
    spu.set_core_attr(Spu2::kNoiseClock << 1, 0x30);
    spu.set_core_attr(Spu2::kNoiseClock << 1 | 1, 0x3f);
    spu.set_switch(Spu2::kNon << 8, 1);
    spu.set_switch(Spu2::kKon << 8, 1);
    std::vector<int16_t> out(2 * 1700);
    spu.render(out.data(), 1700);
    CHECK(spu.voice_on(0, 0));
    int changes = 0;
    for (size_t i = 101; i < 1700; ++i) changes += out[2 * i] != out[2 * (i - 1)];
    if (changes < 190 || changes > 201) std::printf("noise changes %d\n", changes);
    CHECK(changes >= 190 && changes <= 201);  // 1599 samples / 8; twice that if the generator ran twice a sample
}

// ---- SSD against a fake disc ----
struct FakeDisc : SoundDisc {
    std::map<std::string, std::vector<uint8_t>> files;
    std::vector<std::string> order;
    bool find(const std::string& path, uint32_t& lba, uint32_t& size) override {
        for (size_t i = 0; i < order.size(); ++i)
            if (order[i] == path) return lba = static_cast<uint32_t>(i), size = static_cast<uint32_t>(files[path].size()), true;
        return false;
    }
    bool read(uint32_t lba, uint64_t offset, std::span<uint8_t> bytes) override {
        const auto& f = files[order.at(lba)];
        if (offset + bytes.size() > f.size()) return false;
        std::memcpy(bytes.data(), f.data() + offset, bytes.size());
        return true;
    }
    void add(const std::string& p, std::vector<uint8_t> d) { files[p] = std::move(d), order.push_back(p); }
};

static void put_be(std::vector<uint8_t>& v, size_t o, uint32_t x) { for (int i = 0; i < 4; ++i) v[o + i] = static_cast<uint8_t>(x >> (24 - 8 * i)); }
static void put_le(std::vector<uint8_t>& v, size_t o, uint32_t x) { for (int i = 0; i < 4; ++i) v[o + i] = static_cast<uint8_t>(x >> (8 * i)); }
static void put16(std::vector<uint8_t>& v, size_t o, uint32_t x) { v[o] = static_cast<uint8_t>(x), v[o + 1] = static_cast<uint8_t>(x >> 8); }

static void test_ssd() {
    FakeDisc disc;
    // A VAC with two entries of 3 blocks each.
    std::vector<uint8_t> vac(16 + 2 * 0x50 + 96, 0);
    std::memcpy(vac.data(), "VACp", 4);
    put_le(vac, 4, 2 * 0x50), put_le(vac, 8, 96), put_le(vac, 12, 2);
    for (int e = 0; e < 2; ++e) {
        std::memcpy(&vac[16 + e * 0x50], "VAGp", 4);
        put_be(vac, 16 + e * 0x50 + 0x0c, 48), put_be(vac, 16 + e * 0x50 + 0x10, e ? 1000000 : 24000);
        put_le(vac, 16 + e * 0x50 + 0x40, e * 48);
    }
    for (int b = 0; b < 6; ++b) {
        vac[16 + 0xa0 + b * 16] = 4;
        for (int i = 2; i < 16; ++i) vac[16 + 0xa0 + b * 16 + i] = 0x33;
    }
    vac[16 + 0xa0 + 2 * 16 + 1] = kLoopEnd;
    disc.add("\\SOUND\\SE.VAC", vac);
    // A BGM of 4 blocks: left +2000, right -2000.
    std::vector<uint8_t> bgm(4096);
    for (size_t i = 0; i < bgm.size(); i += 2) {
        const int16_t v = (i % 1024) < 512 ? 2000 : -2000;
        bgm[i] = static_cast<uint8_t>(v), bgm[i + 1] = static_cast<uint8_t>(v >> 8);
    }
    disc.add("\\SOUND\\BGM\\BGM01.INF", bgm);
    // A VAG with a header and no sound data.
    std::vector<uint8_t> empty_vag(0x30, 0);
    std::memcpy(empty_vag.data(), "VAGp", 4);
    put_be(empty_vag, 0x10, 22050);
    disc.add("\\SOUND\\EMPTY.VAG", empty_vag);
    // A VAG of two silent blocks, the second ending the sound (end + repeat, as the games' voices end), then the
    // padding block VAG files carry after it (00 07 77 77 ..., a constant 0x7000 if it were played).
    std::vector<uint8_t> padded_vag(0x30 + 3 * 16, 0);
    std::memcpy(padded_vag.data(), "VAGp", 4);
    put_be(padded_vag, 0x0c, 3 * 16), put_be(padded_vag, 0x10, 48000);
    padded_vag[0x30 + 16 + 1] = kLoopEnd | kLoopRepeat;
    padded_vag[0x30 + 32 + 1] = kLoopEnd | kLoopRepeat | kLoopStart;
    for (int i = 2; i < 16; ++i) padded_vag[0x30 + 32 + i] = 0x77;
    disc.add("\\SOUND\\PADDED.VAG", padded_vag);

    SoundSystem sys(disc);
    SsdServer ssd(sys);
    ssd.start();
    std::vector<uint8_t> send(0x80, 0), recv(16, 0);
    auto rpc = [&](uint32_t fn) {
        std::fill(recv.begin(), recv.end(), uint8_t{0});
        sys.call(kSsdRpcId, fn, send, recv);
        return uint32_t(recv[0]) | uint32_t(recv[1]) << 8 | uint32_t(recv[2]) << 16 | uint32_t(recv[3]) << 24;
    };
    put_le(send, 0, 0xffffffff), put_le(send, 4, 0);
    std::strcpy(reinterpret_cast<char*>(&send[8]), "cdrom0:\\SOUND\\SE.VAC;1");
    const uint32_t bank = rpc(0x300);
    CHECK(bank != 0);
    const auto* v = ssd.vac(bank);
    CHECK(v && v->entries.size() == 2 && v->entries[0].pitch == 0x800 && v->entries[1].address == v->base + 48);
    CHECK(v && v->entries[1].pitch == 0x3fff);  // 1 MHz: the pitch register's top, not 16 bits wrapped (0x5555)
    // Play entry 0 on core 0 voice 3.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, (0u << 16) | (3 << 1)), put_le(send, 4, bank), put_le(send, 8, 0);
    rpc(0x700);
    std::vector<int16_t> out(2 * 2000);
    sys.render(out.data(), 20);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().voice_on(0, 3));
    }
    sys.render(out.data(), 960);
    {
        std::lock_guard g(sys.lock());
        CHECK(!sys.spu().voice_on(0, 3));  // 3 blocks at half speed have ended
    }
    // Fade voice 3 to 0x1000/0x2000 over 4 ticks.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 3 << 1), put_le(send, 4, 4), put_le(send, 8, 0x2000u << 16 | 0x1000);
    rpc(0x80);
    sys.render(out.data(), 200 * 6);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().get_param(3 << 1) == 0x1000 && sys.spu().get_param((3 << 1) | 0x100) == 0x2000);
    }
    // A fade starts from the voice's volume now: voice 4 at 0x2000 (VOLX 0x4000) towards 0x2000 stays near 0x2000
    // (masking VOLX with 0x3fff started it from 0: a drop to silence, then a climb).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put16(send, 2, 4), put16(send, 4, 0x2000), put16(send, 6, 0x2000);
    rpc(0x60);
    sys.render(out.data(), 8);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 4 << 1), put_le(send, 4, 8), put_le(send, 8, 0x2000u << 16 | 0x2000);
    rpc(0x80);
    sys.render(out.data(), 230);
    {
        std::lock_guard g(sys.lock());
        const uint16_t l = sys.spu().get_param(4 << 1);
        if (l < 0x1f00) std::printf("fade from 0x2000: 0x%x after a tick\n", l);
        CHECK(l >= 0x1f00 && l <= 0x2000);
    }
    // A second fade of a voice replaces its first: voice 5 fading in over 40 ticks, then out over 2, is silent
    // after them (both stepped it before, the fade-in going on to 0x3000 once the fade-out had ended).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put16(send, 2, 5);
    rpc(0x60);
    sys.render(out.data(), 8);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 5 << 1), put_le(send, 4, 40), put_le(send, 8, 0x3000u << 16 | 0x3000);
    rpc(0x80);
    sys.render(out.data(), 200 * 3);
    put_le(send, 4, 2), put_le(send, 8, 0);
    rpc(0x80);
    for (int i = 0; i < 2; ++i) sys.render(out.data(), 200 * 6);  // (out holds 2000 frames)
    {
        std::lock_guard g(sys.lock());
        const uint16_t l = sys.spu().get_param(5 << 1), r = sys.spu().get_param((5 << 1) | 0x100);
        if (l || r) std::printf("two fades on voice 5: 0x%x/0x%x after the second\n", l, r);
        CHECK(l == 0 && r == 0);
    }
    // ENDX of voice 3 (its sample ended), and of a voice number past 23 (0, not a shift by 40).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put16(send, 2, 3);
    CHECK(rpc(0x70) == 1);
    put16(send, 2, 40);
    CHECK(rpc(0x70) == 0);
    // BGM on core 1 with autoplay.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 1), put_le(send, 4, 1), put_le(send, 8, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[0x10]), "\\SOUND\\BGM\\BGM01.INF");
    const uint32_t bh = rpc(0x2000);
    CHECK(bh != 0 && ssd.bstream_state(bh) == 3);
    ssd.wait_idle();
    sys.render(out.data(), 960);
    sys.render(out.data(), 64);
    CHECK(out[0] > 400 && out[1] < -400);  // left positive, right negative (after the volumes)
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, bh);
    rpc(0x5000);
    CHECK(ssd.bstream_state(bh) == 0);
    rpc(0x4000);
    // A BGM that doesn't loop plays to its end, and plays again when asked (it stayed "ended", silent, for good).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 1), put_le(send, 4, 0), put_le(send, 8, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[0x10]), "\\SOUND\\BGM\\BGM01.INF");
    const uint32_t once = rpc(0x2000);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, once), put_le(send, 4, 0);
    rpc(0x7000);
    for (int round = 0; round < 2; ++round) {
        put_le(send, 4, 0);
        rpc(0x3000);
        CHECK(ssd.bstream_state(once) == 3);
        int loud = 0;
        for (int i = 0; i < 40 && ssd.bstream_state(once) == 3; ++i) {
            ssd.wait_idle();
            sys.render(out.data(), 256);
            for (size_t k = 0; k < 256; ++k) loud = std::max(loud, std::abs(int(out[2 * k])));
        }
        if (loud <= 400) std::printf("BGM play %d: peak %d\n", round + 1, loud);
        CHECK(loud > 400);                          // heard, the second time too
        CHECK(ssd.bstream_state(once) == 0);        // and stopped at its end
    }
    rpc(0x4000);
    // A voice stream of an empty VAG, with autoplay: an error (-1), not "loading" (2) for ever.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put16(send, 2, 5), put16(send, 4, 1), put_le(send, 8, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[0x10]), "\\SOUND\\EMPTY.VAG");
    const uint32_t vh = rpc(0x20000);
    CHECK(vh != 0);
    ssd.wait_idle();
    CHECK(ssd.vstream_state(vh) == -1);
    // A voice stream ends with its sound's end flag: the padding after it is never heard (it was: a 0.6 ms pulse at
    // 0x7000 at the end of each of tbg1's guide voices and jingles).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put16(send, 2, 6), put_le(send, 8, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[0x10]), "\\SOUND\\PADDED.VAG");
    const uint32_t ph = rpc(0x20000);
    CHECK(ph != 0);
    ssd.wait_idle();
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, ph);
    rpc(0x70000);  // no loop
    rpc(0x30000);
    CHECK(ssd.vstream_state(ph) == 5);
    int padded_peak = 0;
    for (int i = 0; i < 8; ++i) {
        sys.render(out.data(), 200);
        for (size_t k = 0; k < 400; ++k) padded_peak = std::max(padded_peak, std::abs(int(out[k])));
    }
    if (padded_peak > 16) std::printf("voice stream's padding heard: peak %d\n", padded_peak);
    CHECK(padded_peak <= 16);
    CHECK(ssd.vstream_state(ph) == 0);  // and the stream ended
}

// ---- The IOP side, faked: IOP and EE memory as plain arrays, a bump heap ----
struct FakeIop : SoundIop {
    std::vector<uint8_t> iop = std::vector<uint8_t>(2u << 20), ee = std::vector<uint8_t>(32u << 20);
    uint32_t heap = 0x100000;
    void ee_write(uint32_t a, std::span<const uint8_t> b) override { std::memcpy(&ee[a & 0x1ffffff], b.data(), b.size()); }
    void iop_read(uint32_t a, std::span<uint8_t> b) override { std::memcpy(b.data(), &iop[a], b.size()); }
    void iop_write(uint32_t a, std::span<const uint8_t> b) override { std::memcpy(&iop[a], b.data(), b.size()); }
    uint32_t iop_alloc(uint32_t n) override { const uint32_t a = heap; heap += (n + 63) & ~63u; return a; }
    void iop_free(uint32_t) override {}
    uint32_t ee32(uint32_t a) const { a &= 0x1ffffff; return uint32_t(ee[a]) | uint32_t(ee[a + 1]) << 8 | uint32_t(ee[a + 2]) << 16 | uint32_t(ee[a + 3]) << 24; }
    uint16_t ee16(uint32_t a) const { a &= 0x1ffffff; return static_cast<uint16_t>(ee[a] | ee[a + 1] << 8); }
};

static uint32_t get_le(const std::vector<uint8_t>& v, size_t o) { return uint32_t(v[o]) | uint32_t(v[o + 1]) << 8 | uint32_t(v[o + 2]) << 16 | uint32_t(v[o + 3]) << 24; }

// A made-up libsd preset table laid out as libsd's (invented values: no game data): sizes, then 10 records.
static std::vector<uint8_t> fake_libsd() {
    std::vector<uint8_t> img(0x100 + 40 + 10 * 0x44 + 0x40, 0);
    const size_t sizes = 0x100, recs = sizes + 40;
    for (unsigned m = 0; m < 10; ++m) {
        put_le(img, sizes + 4 * m, m ? 0x100 + m * 0x10 : 2);
        if (!m) continue;
        const size_t r = recs + m * 0x44 + 4;
        for (unsigned i = 0; i < 30; ++i) put16(img, r + 2 * i, (i == 2 || (i >= 3 && i <= 9)) ? 0x4000 : 0x10 + i + m);
        put16(img, r + 0x3c, 0x8000), put16(img, r + 0x3e, 0x8000);
    }
    return img;
}

static void test_reverb() {
    const auto img = fake_libsd();
    Spu2::EffectPresets p;
    CHECK(find_effect_presets(img, p));
    CHECK(p[0].size == 2 && p[3].size == 0x130 && p[3].regs[10] == 0x10 + 10 + 3 && p[3].regs[30] == 0x8000);
    std::vector<uint8_t> junk(0x1000, 0x55);
    Spu2::EffectPresets q;
    CHECK(!find_effect_presets(junk, q));
    // A work area of 0x20000000 x 8 bytes is past sound memory, though the product wraps to 0 in 32 bits.
    auto wrapped = img;
    put_le(wrapped, 0x100 + 4 * 4, 0x20000000);
    CHECK(!find_effect_presets(wrapped, q));

    Spu2 spu;
    spu.set_effect_presets(p);
    spu.set_addr(Spu2::kEea << 8 | 0, 0x1ffff);
    spu.set_effect_attr(0, 0x103, 0x2000, 0x2000, 0, 0);
    CHECK(spu.get_addr(Spu2::kEsa << 8 | 0) == 0x1ffff + 1 - 0x130 * 8);
    CHECK(spu.reverb(0).mLSAME == (0x10u + 10 + 3) * 4 && spu.reverb(0).vLIN == static_cast<int16_t>(0x8000));
    // Echo: the delay moves the same-side reflection, the feedback is the wall volume.
    spu.set_effect_attr(0, 7, 0x2000, 0x2000, 3, 127);
    CHECK(spu.reverb(0).mLSAME == ((4u << 6) - (0x10 + 0 + 7)) * 4 && spu.reverb(0).vWALL == 0x7ffe);
    // A voice into the reverb gives a tail after it stops.
    Spu2 s2;
    s2.set_effect_presets(p);
    s2.set_addr(Spu2::kEea << 8 | 1, 0x1fffff);
    s2.set_effect_attr(1, 0x105, 0x3fff, 0x3fff, 0, 0);
    s2.set_core_attr(Spu2::kEffectEnable << 1 | 1, 1);
    s2.set_param(0x0980 | 1, 0x3fff), s2.set_param(0x0a80 | 1, 0x3fff);
    s2.set_switch(Spu2::kVmixEL << 8 | 1, 1), s2.set_switch(Spu2::kVmixER << 8 | 1, 1);
    uint8_t blk[32] = {0x00, kLoopStart, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77,
                       0x00, kLoopEnd};
    s2.write_ram(0x1000, blk);
    s2.set_param(0x0001, 0x3fff), s2.set_param(0x0101, 0x3fff), s2.set_param(0x0201, 0x1000);
    s2.set_addr(Spu2::kSsa << 8 | 1, 0x1000);
    s2.set_switch(Spu2::kKon << 8 | 1, 1);
    std::vector<int16_t> out(2 * 4000);
    s2.render(out.data(), 4000);
    int tail = 0;
    for (size_t i = 200; i < 4000; ++i) tail = std::max(tail, std::abs(int(out[2 * i])));
    CHECK(tail > 0);
}

// ---- HD/BD and SQ, built by hand in the layouts of the game's banks (synth_hd.hpp, synth_sq.hpp) ----
static void chunk_head(std::vector<uint8_t>& v, size_t o, const char* type, uint32_t size) {
    std::memcpy(&v[o], "IECS", 4);
    for (int i = 0; i < 4; ++i) v[o + 4 + i] = static_cast<uint8_t>(type[3 - i]);
    put_le(v, o + 8, size);
}

// MODHSYN's level at full volumes and velocity: 127^4 >> 14.
constexpr unsigned kFull = 127u * 127 * 127 * 127 >> 14;

static std::vector<uint8_t> make_hd(uint8_t attr = 0x0f) {
    std::vector<uint8_t> hd(0x118, 0);
    chunk_head(hd, 0, "Vers", 0x10);
    chunk_head(hd, 0x10, "Head", 0x40);
    put_le(hd, 0x1c, 0x118), put_le(hd, 0x20, 48);
    put_le(hd, 0x24, 0xd8), put_le(hd, 0x28, 0xb8), put_le(hd, 0x2c, 0x70), put_le(hd, 0x30, 0x50), put_le(hd, 0x34, 0xffffffff);
    chunk_head(hd, 0x50, "Vagi", 0x20), put_le(hd, 0x5c, 0), put_le(hd, 0x60, 0x18);
    put_le(hd, 0x68, 0), put16(hd, 0x6c, 48000);
    chunk_head(hd, 0x70, "Smpl", 0x48), put_le(hd, 0x7c, 0), put_le(hd, 0x80, 0x18);
    put16(hd, 0x88, 0), hd[0x88 + 2] = 0, hd[0x88 + 4] = 127, hd[0x88 + 11] = 60, hd[0x88 + 13] = 64, hd[0x88 + 16] = 127;
    put16(hd, 0x88 + 18, 0x000f), put16(hd, 0x88 + 20, 0x1fc0);
    hd[0x88 + 41] = attr;  // the sample's SPU attribute: dry L/R, effect L/R, core 0/1
    chunk_head(hd, 0xb8, "Sset", 0x20), put_le(hd, 0xc4, 0), put_le(hd, 0xc8, 0x18);
    hd[0xd0 + 2] = 127, hd[0xd0 + 3] = 1, put16(hd, 0xd4, 0);
    chunk_head(hd, 0xd8, "Prog", 0x40), put_le(hd, 0xe4, 0), put_le(hd, 0xe8, 0x18);
    put_le(hd, 0xf0, 0x10), hd[0xf4] = 1, hd[0xf5] = 20, hd[0xf6] = 127, hd[0xf7] = 64;
    hd[0x100 + 4] = 127, hd[0x100 + 16] = 127, hd[0x100 + 17] = 64;
    return hd;
}

// A program change with bit 7 set (no delta after it), a loop start (NRPN 0, id 1), notes on channels 0 and 1 for a
// quarter note at 120 bpm, one-byte note-offs, and a loop end that goes back twice more (NRPN 1, id 1, count 2).
static std::vector<uint8_t> make_sq() {
    const uint8_t ev[] = {0x00, 0xff, 0x51, 0x03, 0x07, 0xa1, 0x20, 0x00, 0xc0, 0x80,
                          0xb0, 0x63, 0x00, 0x00, 0x06, 0x01, 0x00,
                          0x90, 60, 100 | 0x80, 0x91, 62, 100, 0x83, 0x60,
                          0x80, 60, 0x00, 0x81, 62, 0x00,
                          0xb0, 0x63, 0x01, 0x00, 0x06, 0x01, 0x00, 0x26, 0x02, 0x00,
                          0xff, 0x2f, 0x00};
    std::vector<uint8_t> sq(0x56 + sizeof ev, 0);
    chunk_head(sq, 0, "Vers", 0x10);
    chunk_head(sq, 0x10, "Sequ", 0x20);
    put_le(sq, 0x1c, static_cast<uint32_t>(sq.size())), put_le(sq, 0x20, 0xffffffff), put_le(sq, 0x24, 0x30);
    put_le(sq, 0x28, 0xffffffff), put_le(sq, 0x2c, 0xffffffff);
    chunk_head(sq, 0x30, "Midi", static_cast<uint32_t>(sq.size() - 0x30));
    put_le(sq, 0x3c, 0), put_le(sq, 0x40, 0x14);
    put_le(sq, 0x44, 6), put16(sq, 0x48, 480);
    std::memcpy(&sq[0x4a], ev, sizeof ev);
    return sq;
}

static std::vector<uint8_t> make_adpcm(size_t blocks, bool loop) {
    std::vector<uint8_t> d(16 * blocks, 0x11);
    for (size_t b = 0; b < blocks; ++b) d[16 * b] = 0x00, d[16 * b + 1] = 0;
    d[1] = kLoopStart;
    d[16 * (blocks - 1) + 1] = loop ? kLoopEnd | kLoopRepeat : kLoopEnd;
    return d;
}

static void test_hd_sq() {
    const auto hd = make_hd();
    const HdBank b = HdBank::parse(hd);
    CHECK(b.vags.size() == 1 && b.samples.size() == 1 && b.sets.size() == 1 && b.programs.size() == 1);
    const auto v = b.note_on(0, 72, 127, 64, 127, 0);
    // MODHSYN's level, the pan's gain 128 a side at the centre (0x3fff before).
    CHECK(v.size() == 1 && v[0].pitch == 0x2000 && v[0].vol_l == kFull && v[0].vol_r == kFull && v[0].adsr2 == 0x1fc0);
    CHECK(b.note_on(0, 60, 127, 0, 127, 0)[0].vol_r == 0 && b.note_on(1, 60, 127, 64, 127, 0).empty());
    CHECK(pitch_for(24000, 0) == 0x800 && pitch_for(48000, 1200) == 0x2000);
    {  // the sample set's velocity range (64-127 here): a softer note doesn't sound it
        auto layered = hd;
        layered[0xd0 + 1] = 64;
        const HdBank lb = HdBank::parse(layered);
        CHECK(lb.note_on(0, 60, 40, 64, 127, 0).empty() && lb.note_on(0, 60, 100, 64, 127, 0).size() == 1);
    }
    // The set's velocity curve (MODHSYN 0x91a4): curve 0 (641 of tbg2's 769 sets) is linear, 2 squares. Every set
    // squared it: velocity 64 at a quarter of the level, not half.
    CHECK(velocity_curve(64, 0) == 64 && velocity_curve(0, 0) == 1 && velocity_curve(64, 2) == 32 && velocity_curve(5, 2) == 1);
    CHECK(velocity_curve(100, 1) == 28 && velocity_curve(100, 3) == 128 - 78 && velocity_curve(100, 5) == 6 && velocity_curve(100, 7) == 28);
    CHECK(b.note_on(0, 72, 64, 64, 127, 0)[0].vol_l == (127u * 127 * 127 * 64 >> 14));
    {
        auto squared = hd;
        squared[0xd0] = 2;
        CHECK(HdBank::parse(squared).note_on(0, 72, 64, 64, 127, 0)[0].vol_l == (127u * 127 * 127 * 32 >> 14));
    }
    // The pan law (0x4c84): linear in 63 steps a side, 128 the full gain.
    CHECK(pan_gains(64, 0).left == 128 && pan_gains(64, 0).right == 128);
    CHECK(pan_gains(64, 32).left == 31 * 128 / 63 && pan_gains(64, 32).right == 128 && pan_gains(64, 63).left == 0);
    CHECK(pan_gains(64, -62).right == 2 && pan_gains(64, -63).right == 0 && pan_gains(0, 0).right == 0 && pan_gains(127, 0).left == 0);
    // Bends through the split's ranges, 1/128 semitones (0x479c).
    CHECK(bend_fine(8191, 0x100, 0x100) == 255 && bend_fine(-8192, 0x100, 0x100) == -256);
    CHECK(bend_fine(-8192, 0, 0xc00) == 0 && bend_fine(8191, 0, 0xc00) == 3071 && bend_fine(-1, 0x100, 0) == 0);
    {  // detunes are 1/128 semitones: 64 is half a semitone (it was 64 cents)
        auto detuned = hd;
        detuned[0x88 + 12] = 64;
        CHECK(HdBank::parse(detuned).note_on(0, 72, 127, 64, 127, 0)[0].pitch == pitch_for(48000, 1250));
    }

    const auto sq = make_sq();
    const auto seqs = parse_sq(sq);
    CHECK(seqs.size() == 1 && seqs[0].start == 0x4a && seqs[0].division == 480);
    struct Rec : SqPlayer::Sink {
        int on = 0, off = 0, prog = -1, on1 = 0;
        void note_on(unsigned ch, unsigned n, unsigned v) override { on += n == 60 && v == 100; on1 += ch == 1 && n == 62; }
        void note_off(unsigned, unsigned n) override { off += n == 60; }
        void program(unsigned, unsigned p) override { prog = static_cast<int>(p); }
        void control(unsigned, unsigned, unsigned) override {}
        void bend(unsigned, int) override {}
    } rec;
    SqPlayer pl(sq, seqs[0]);
    CHECK(pl.advance(0.25, rec) && rec.on == 1 && rec.on1 == 1 && rec.off == 0 && rec.prog == 0);  // a quarter at 120 bpm is 0.5 s
    CHECK(pl.advance(0.3, rec) && rec.on == 2 && rec.off == 1);  // looped back
    CHECK(pl.advance(0.5, rec) && rec.on == 3 && rec.off == 2);
    CHECK(!pl.advance(0.5, rec) && rec.on == 3 && rec.off == 3 && rec.on1 == 3);  // the third time it goes on to the end
}

// ---- LIBSND2 end to end on a fake disc and IOP ----
static void add_chunk(std::vector<uint8_t>& f, const char tag[5], const std::vector<uint8_t>& data) {
    const size_t o = f.size();
    f.resize(o + 16 + data.size());
    std::memcpy(&f[o], tag, 4);
    put_le(f, o + 4, static_cast<uint32_t>(data.size()));
    if (!data.empty()) std::memcpy(&f[o + 16], data.data(), data.size());
}

static void test_snd2() {
    FakeDisc disc;
    disc.add("\\MODULES\\LIBSD.IRX", fake_libsd());
    std::vector<uint8_t> saf(0x10 + 2 * 12, 0);
    saf[0x10] = 4, saf[0x11] = 0, saf[0x12] = 72, saf[0x14] = 127, saf[0x15] = 1, saf[0x18] = 127;
    saf[0x1c] = 0, saf[0x1d] = 0, saf[0x20] = 127, saf[0x21] = 2, saf[0x24] = 127;
    std::vector<uint8_t> bank;
    add_chunk(bank, "SAF ", saf);
    add_chunk(bank, "HD  ", make_hd());
    add_chunk(bank, "BD  ", make_adpcm(3, true));
    add_chunk(bank, "SQ  ", make_sq());
    add_chunk(bank, "END ", {});
    disc.add("\\SOUND.FPD", bank);

    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    Snd2Server snd(sys, nullptr);
    snd.start();
    std::vector<uint8_t> init(0x100, 0), recv(0x40, 0);
    // The masks are the voices reserved for others: every voice but core 0's voice 0 (taken as the module's own
    // voices, the note went to core 0's voice 1).
    put_le(init, 0, 0xfffffe), put_le(init, 4, 0xffffff), put_le(init, 8, 0x21e52480), put_le(init, 0x10, 0x20000), put_le(init, 0x14, 0x100000);
    put_le(init, 0x20, 0x1ffff), put_le(init, 0x24, 0x1fffff);
    sys.call(kLibSnd2RpcId, 0x9010, init, recv);
    const uint32_t buf = get_le(recv, 0);
    CHECK(buf != 0 && buf == snd.command_buffer());
    uint32_t serial = 0;
    auto send = [&](std::vector<uint32_t> words) {
        std::vector<uint8_t> b(0x400, 0);
        put_le(b, 0, ++serial);
        for (size_t i = 0; i < words.size(); ++i) put_le(b, 4 + 4 * i, words[i]);
        put_le(b, 0x3ec, static_cast<uint32_t>(words.size()));
        std::memcpy(&iop.iop[buf], b.data(), b.size());
    };
    std::vector<int16_t> out(2 * 48000);
    const uint32_t st = 0x1e52480;
    send({2u << 28 | 0u << 23 | 1u << 22 | 1u, 0x10000, 0});
    sys.render(out.data(), 200);
    CHECK(iop.ee32(st + 0x104) == serial && (iop.ee32(st + 0x100) & 1) == 1);
    snd.wait_idle();
    sys.render(out.data(), 200);
    CHECK(iop.ee32(st + 0x100) == 2 && iop.ee32(st + 0x108) == 0 && snd.bank_loaded(0));
    // Attach to port 3, play SE 0 (the HD note) as handle 5.
    send({5u << 28 | 3u << 24, 6u << 28 | 3u << 24 | 0u << 15 | 127u << 8 | 64u, 5u << 21});
    sys.render(out.data(), 400);
    CHECK(iop.ee16(st) == 5 && iop.ee[st + 2] == 1);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().voice_on(0, 0) && sys.spu().get_param(Spu2::kPitch << 8 | 0) == 0x2000);
    }
    send({7u << 28 | 5u << 14});
    sys.render(out.data(), 4000);
    CHECK(iop.ee[st + 2] == 0 && snd.instance_state(5) == 0);
    // SE 1: the sequence (a quarter note at 120 bpm, played three times), handle 6.
    send({6u << 28 | 3u << 24 | 1u << 15 | 127u << 8 | 64u, 6u << 21});
    sys.render(out.data(), 12000);
    CHECK(snd.instance_state(6) == 1);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().voice_on(0, 0) || sys.spu().voice_on(0, 1));
    }
    sys.render(out.data(), 48000);
    CHECK(snd.instance_state(6) == 1);
    sys.render(out.data(), 48000);
    CHECK(snd.instance_state(6) == 0);
    // The effect command, as tbg2 sends it: mode 5 (libsd's hall: the mode was taken as 1-based, studio C), core 1,
    // feedback 30, depth 0x1000. The depth fades out (it is 0 already), 4 ticks at 0, the mode, a fade in over 100.
    auto core1 = [&](auto get) {
        std::lock_guard g(sys.lock());
        return get(sys.spu());
    };
    auto evol = [](const Spu2& spu) { return spu.get_param(Spu2::kEvolL << 8 | 0x80 | 1); };
    auto enabled = [](const Spu2& spu) { return spu.get_core_attr(Spu2::kEffectEnable << 1 | 1) != 0; };
    CHECK(!core1(enabled));  // LIBSND2's own start: mode 0, off
    send({13u << 28 | 5u << 24 | 30u << 10 | 1u << 9, 0x1000u << 16 | 0x1000u});
    sys.render(out.data(), 200 * 50);
    CHECK(!core1(enabled) && core1(evol) == 0);
    sys.render(out.data(), 200 * 60);
    CHECK(core1(enabled) && core1([](const Spu2& spu) { return spu.reverb(1).mLSAME; }) == (0x10u + 10 + 5) * 4);
    const unsigned mid = core1(evol);
    CHECK(mid > 0 && mid < 0x1000);
    sys.render(out.data(), 200 * 100);
    CHECK(core1(evol) == 0x1000);
    // The depth alone moves over 10 ticks, the mode kept.
    send({13u << 28 | 5u << 24 | 30u << 10 | 1u << 9, 0x800u << 16 | 0x800u});
    sys.render(out.data(), 200 * 12);
    CHECK(core1(evol) == 0x800 && core1(enabled));
    // Mode 0 turns the effect off (it was kept running, its depth only set).
    send({13u << 28 | 0u << 24 | 1u << 9, 0});
    sys.render(out.data(), 200 * 110);
    CHECK(!core1(enabled));
}

// Each note's sends and core are its HD sample's SPU attribute, as MODHSYN sets them at key-on (every note went to
// the first free voice and the init's sends: core 0, and the reverb for samples the game made dry).
static void test_snd2_sends(uint8_t attr, unsigned core, bool dry, bool wet) {
    FakeDisc disc;
    disc.add("\\MODULES\\LIBSD.IRX", fake_libsd());
    std::vector<uint8_t> saf(0x10 + 12, 0);
    saf[0x10] = 4, saf[0x11] = 0, saf[0x12] = 72, saf[0x14] = 127, saf[0x15] = 1, saf[0x18] = 127;
    std::vector<uint8_t> bank;
    add_chunk(bank, "SAF ", saf);
    add_chunk(bank, "HD  ", make_hd(attr));
    add_chunk(bank, "BD  ", make_adpcm(3, true));
    add_chunk(bank, "END ", {});
    disc.add("\\SOUND.FPD", bank);
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    Snd2Server snd(sys, nullptr);
    snd.start();
    std::vector<uint8_t> init(0x100, 0), recv(0x40, 0);
    // No voice reserved on core 0, core 1's first four (tbg2's masks): core 1 has fewer free voices.
    put_le(init, 0, 0), put_le(init, 4, 0xf), put_le(init, 8, 0x21e52480), put_le(init, 0x10, 0x20000), put_le(init, 0x14, 0x100000);
    put_le(init, 0x20, 0x1ffff), put_le(init, 0x24, 0x1fffff);
    sys.call(kLibSnd2RpcId, 0x9010, init, recv);
    const uint32_t buf = get_le(recv, 0);
    uint32_t serial = 0;
    auto send = [&](std::vector<uint32_t> words) {
        std::vector<uint8_t> b(0x400, 0);
        put_le(b, 0, ++serial);
        for (size_t i = 0; i < words.size(); ++i) put_le(b, 4 + 4 * i, words[i]);
        put_le(b, 0x3ec, static_cast<uint32_t>(words.size()));
        std::memcpy(&iop.iop[buf], b.data(), b.size());
    };
    std::vector<int16_t> out(2 * 400);
    send({2u << 28 | 0u << 23 | 1u << 22 | 1u, 0x10000, 0});
    sys.render(out.data(), 200);
    snd.wait_idle();
    sys.render(out.data(), 200);
    send({5u << 28 | 3u << 24, 6u << 28 | 3u << 24 | 0u << 15 | 127u << 8 | 64u, 5u << 21});
    sys.render(out.data(), 400);
    std::lock_guard g(sys.lock());
    const Spu2& spu = sys.spu();
    const unsigned v = core ? 4 : 0;  // the first voice of the core outside the masks
    CHECK(spu.voice_on(core, v) && !spu.voice_on(core ^ 1, core ? 0 : 4));
    const auto sw = [&](Spu2::Switch which) { return (spu.get_switch(static_cast<uint16_t>(which << 8 | core)) >> v & 1) != 0; };
    CHECK(sw(Spu2::kVmixL) == dry && sw(Spu2::kVmixR) == dry);
    CHECK(sw(Spu2::kVmixEL) == wet && sw(Spu2::kVmixER) == wet);
}

// An instance's fader is the one its SAF entry's byte 9 names (LIBSND2 0x5a14 + 16 x byte 9), not its port's:
// tbg2's effects (fader 1) are played on port 0, and followed fader 0, which the game never moves.
static void test_snd2_port_fader() {
    FakeDisc disc;
    disc.add("\\MODULES\\LIBSD.IRX", fake_libsd());
    std::vector<uint8_t> saf(0x10 + 12, 0);
    saf[0x10] = 4, saf[0x11] = 0, saf[0x12] = 72, saf[0x14] = 127, saf[0x15] = 1, saf[0x18] = 127, saf[0x19] = 4;
    std::vector<uint8_t> bank;
    add_chunk(bank, "SAF ", saf);
    add_chunk(bank, "HD  ", make_hd());
    add_chunk(bank, "BD  ", make_adpcm(3, true));
    add_chunk(bank, "END ", {});
    disc.add("\\SOUND.FPD", bank);
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    Snd2Server snd(sys, nullptr);
    snd.start();
    std::vector<uint8_t> init(0x100, 0), recv(0x40, 0);
    put_le(init, 0, 0), put_le(init, 4, 0xffffff), put_le(init, 8, 0x21e52480), put_le(init, 0x10, 0x20000), put_le(init, 0x14, 0x100000);
    put_le(init, 0x20, 0x1ffff), put_le(init, 0x24, 0x1fffff);
    sys.call(kLibSnd2RpcId, 0x9010, init, recv);
    const uint32_t buf = get_le(recv, 0);
    uint32_t serial = 0;
    auto send = [&](std::vector<uint32_t> words) {
        std::vector<uint8_t> b(0x400, 0);
        put_le(b, 0, ++serial);
        for (size_t i = 0; i < words.size(); ++i) put_le(b, 4 + 4 * i, words[i]);
        put_le(b, 0x3ec, static_cast<uint32_t>(words.size()));
        std::memcpy(&iop.iop[buf], b.data(), b.size());
    };
    std::vector<int16_t> out(2 * 200 * 30);
    send({2u << 28 | 0u << 23 | 1u << 22 | 1u, 0x10000, 0});
    sys.render(out.data(), 200);
    snd.wait_idle();
    sys.render(out.data(), 200);
    CHECK(snd.bank_loaded(0));
    // Ports 3 and 4 on bank 0; fader 3 to 0 at once; SE 0 (fader 4) played on port 3.
    send({5u << 28 | 3u << 24, 5u << 28 | 4u << 24, 15u << 28 | 1u << 23 | 3u << 16 | 0u,
          6u << 28 | 3u << 24 | 0u << 15 | 127u << 8 | 64u, 8u << 21});
    sys.render(out.data(), 400);
    auto loudest = [&] {
        std::lock_guard g(sys.lock());
        unsigned v = 0;
        for (unsigned i = 0; i < 8; ++i)
            if (sys.spu().voice_on(0, i)) v = std::max<unsigned>(v, sys.spu().get_param(static_cast<uint16_t>(i << 1)));
        return v;
    };
    CHECK(snd.instance_state(8) == 1);
    CHECK(loudest() > 0);
    // Fader 4 turns it down to 0: the module sends level 0, MODHSYN's curve takes it as velocity 1 (0x91a4; 0xab34
    // has no other case and LIBSND2's tick stops a sound only at a fade of 0), so it still plays: 127^3 x 1 >> 14 =
    // 125, x 0x148 >> 8 = 160.
    send({15u << 28 | 1u << 23 | 4u << 16 | 0u});
    sys.render(out.data(), 400);
    CHECK(loudest() == 160 && snd.instance_state(8) == 1);
    // A fade-out (op 7, 10 x 4 ticks) followed by a volume (op 8): the fade still ends the sound (they shared one
    // volume, and op 8 cancelled the stop).
    send({15u << 28 | 1u << 23 | 4u << 16 | 127u, 7u << 28 | 8u << 14 | 10u, 8u << 28 | 8u << 16 | 100u});
    sys.render(out.data(), 200 * 20);
    CHECK(snd.instance_state(8) == 1 && loudest() > 160);
    sys.render(out.data(), 200 * 30);
    CHECK(snd.instance_state(8) == 0);
}

// A LIBSND2 rig: one bank of an HD (its sample's release slow, so a released note still sounds) and an SQ of
// `events`, SE 0 the sequence played on port 3 as handle 9, the masks leaving core 0's voices 0 and 1.
static std::vector<uint8_t> make_sq_events(const std::vector<uint8_t>& ev) {
    std::vector<uint8_t> sq(0x4a + ev.size() + 12, 0);
    chunk_head(sq, 0, "Vers", 0x10);
    chunk_head(sq, 0x10, "Sequ", 0x20);
    put_le(sq, 0x1c, static_cast<uint32_t>(sq.size())), put_le(sq, 0x20, 0xffffffff), put_le(sq, 0x24, 0x30);
    put_le(sq, 0x28, 0xffffffff), put_le(sq, 0x2c, 0xffffffff);
    chunk_head(sq, 0x30, "Midi", static_cast<uint32_t>(sq.size() - 0x30));
    put_le(sq, 0x3c, 0), put_le(sq, 0x40, 0x14);
    put_le(sq, 0x44, 6), put16(sq, 0x48, 480);
    std::memcpy(&sq[0x4a], ev.data(), ev.size());
    return sq;
}

struct Snd2Rig {
    FakeDisc disc;
    std::unique_ptr<SoundSystem> sys;
    FakeIop iop;
    std::unique_ptr<Snd2Server> snd;
    uint32_t buf = 0, serial = 0;
    std::vector<int16_t> out = std::vector<int16_t>(2 * 48000);
    // SE 1 is an HD note sound effect (program 0, note 72); mask0 leaves core 0's voices outside it to the module.
    Snd2Rig(std::vector<uint8_t> hd, const std::vector<uint8_t>& events, uint32_t mask0 = 0xfffffc) {
        disc.add("\\MODULES\\LIBSD.IRX", fake_libsd());
        std::vector<uint8_t> saf(0x10 + 24, 0);
        // The sequence's byte 4 is 0, as all 27 of tbg2's are: only an HD note takes it (it silenced the music).
        saf[0x10] = 0, saf[0x11] = 0, saf[0x14] = 0, saf[0x15] = 1, saf[0x18] = 127;
        saf[0x1c] = 4, saf[0x1d] = 0, saf[0x1e] = 72, saf[0x20] = 127, saf[0x24] = 127;
        put16(hd, 0x88 + 20, 0x1fdf);  // sustain held, a slow linear release
        std::vector<uint8_t> bank;
        add_chunk(bank, "SAF ", saf);
        add_chunk(bank, "HD  ", hd);
        add_chunk(bank, "BD  ", make_adpcm(3, true));
        add_chunk(bank, "SQ  ", make_sq_events(events));
        add_chunk(bank, "END ", {});
        disc.add("\\SOUND.FPD", bank);
        sys = std::make_unique<SoundSystem>(disc);
        sys->set_iop(&iop);
        snd = std::make_unique<Snd2Server>(*sys, nullptr);
        snd->start();
        std::vector<uint8_t> init(0x100, 0), recv(0x40, 0);
        put_le(init, 0, mask0), put_le(init, 4, 0xffffff), put_le(init, 8, 0x21e52480), put_le(init, 0x10, 0x20000), put_le(init, 0x14, 0x100000);
        put_le(init, 0x20, 0x1ffff), put_le(init, 0x24, 0x1fffff);
        sys->call(kLibSnd2RpcId, 0x9010, init, recv);
        buf = get_le(recv, 0);
        send({2u << 28 | 0u << 23 | 1u << 22 | 1u, 0x10000, 0});
        render(200);
        snd->wait_idle();
        render(200);
        send({5u << 28 | 3u << 24, 6u << 28 | 3u << 24 | 0u << 15 | 127u << 8 | 64u, 9u << 21});
    }
    ~Snd2Rig() { snd.reset(); }
    void send(std::vector<uint32_t> words) {
        std::vector<uint8_t> b(0x400, 0);
        put_le(b, 0, ++serial);
        for (size_t i = 0; i < words.size(); ++i) put_le(b, 4 + 4 * i, words[i]);
        put_le(b, 0x3ec, static_cast<uint32_t>(words.size()));
        std::memcpy(&iop.iop[buf], b.data(), b.size());
    }
    void render(size_t samples) { sys->render(out.data(), samples); }
    uint16_t param(Spu2::Param p, unsigned voice) {
        std::lock_guard g(sys->lock());
        return sys->spu().get_param(static_cast<uint16_t>(p << 8 | voice << 1));
    }
    bool on(unsigned voice) {
        std::lock_guard g(sys->lock());
        return sys->spu().voice_on(0, voice);
    }
    bool released(unsigned voice) {
        std::lock_guard g(sys->lock());
        return sys->spu().voice_released(0, voice);
    }
    void play_note_se(uint32_t handle) { send({6u << 28 | 3u << 24 | 1u << 15 | 127u << 8 | 64u, handle << 21}); }
};

// Events at 120 bpm, 480 ticks a quarter: a delta of 0x60 is 0.1 s.
static const std::vector<uint8_t> kTempo = {0x00, 0xff, 0x51, 0x03, 0x07, 0xa1, 0x20};
static std::vector<uint8_t> events(std::initializer_list<uint8_t> body) {
    std::vector<uint8_t> e = kTempo;
    e.insert(e.end(), body);
    for (const uint8_t b : std::array<uint8_t, 5>{0x83, 0x60, 0xff, 0x2f, 0x00}) e.push_back(b);
    return e;
}

// MODHSYN's notes: the channel's full volume when the sequence never sets it, a pan change moving a sounding note,
// a group cutting the channel's earlier note, the split's bend ranges, and the voice a steal takes.
static void test_snd2_notes() {
    {  // velocity 127 and no controller: the full level (the channel's volume was 100 of 127); then pan 0 (CC 10)
        Snd2Rig r(make_hd(), events({0x00, 0x90, 60, 127, 0x60, 0xb0, 10, 0}));
        r.render(2400);
        // x LIBSND2's port volume, 0x148 >> 8: past the voice's top at the full level
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == 0x3fff && r.param(Spu2::kVolR, 0) == 0x3fff);
        r.render(4800);
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == 0x3fff && r.param(Spu2::kVolR, 0) == 0);
    }
    {  // channel volume 64: half the level (64 x 128 / 127 = 64 of 128), x 0x148 >> 8 (it was the level as it is)
        Snd2Rig r(make_hd(), events({0x00, 0xb0, 7, 64, 0x00, 0x90, 60, 127}));
        r.render(2400);
        const unsigned want = (kFull * 64 * 128 >> 14) * 0x148 >> 8;
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == want && r.param(Spu2::kVolR, 0) == want);
    }
    {  // two voices, no SE cap: a sound effect's held note on voice 0, then the sequence's two notes; the second
       // takes the first's voice, never the sound effect's (a music note stole the older SE voice)
        Snd2Rig r(make_hd(), events({0x60, 0x90, 60, 127, 0x60, 0x90, 64, 127}));
        r.render(400);  // (the rig's play of SE 0 taken first)
        r.play_note_se(10);
        r.render(400);
        CHECK(r.on(0) && r.param(Spu2::kPitch, 0) == 0x2000 && r.on(1) == false);
        r.render(48000 / 4);
        CHECK(r.on(0) && !r.released(0) && r.param(Spu2::kPitch, 0) == 0x2000);
        CHECK(r.on(1) && r.released(1));
    }
    {  // nine voices, so the SE ports hold one at most (export 19: 9 - 8): a second sound effect takes the first's
       // voice (keyed off, the new note waiting) with eight free; the sequence's note still takes a free one
        Snd2Rig r(make_hd(), events({0x60, 0x90, 60, 127}), 0xfffe00);
        r.render(400);  // (the rig's play of SE 0 taken first)
        r.play_note_se(10);
        r.render(400);
        CHECK(r.on(0) && !r.released(0));
        r.play_note_se(11);
        r.render(400);
        CHECK(r.released(0) && !r.on(1));
        r.render(48000 / 8);
        CHECK(r.on(1) && r.param(Spu2::kPitch, 1) == 0x1000);
    }
    {  // group 1: the second note cuts the first (a fast release, its voice freed) and plays on the other voice
        auto hd = make_hd();
        hd[0x88 + 14] = 1;
        Snd2Rig r(hd, events({0x00, 0x90, 60, 127, 0x60, 0x90, 64, 127}));
        r.render(2400);
        CHECK(r.on(0) && r.param(Spu2::kAdsr2, 0) == 0x1fdf);
        r.render(4800);
        CHECK(r.param(Spu2::kAdsr2, 0) == 0xc021 && r.on(1) && r.param(Spu2::kPitch, 1) == pitch_for(48000, 400));
    }
    {  // a split that bends only up, by 12 semitones: a full bend down leaves the note as it is (it was 2 down)
        auto hd = make_hd();
        put16(hd, 0x100 + 6, 0), put16(hd, 0x100 + 8, 0x600);
        Snd2Rig r(hd, events({0x00, 0x90, 60, 127, 0x60, 0xe0, 0x00, 0x00, 0x60, 0xe0, 0x7f, 0x7f}));
        r.render(2400);
        CHECK(r.param(Spu2::kPitch, 0) == 0x1000);
        r.render(4800);
        CHECK(r.param(Spu2::kPitch, 0) == 0x1000);
        r.render(4800);
        CHECK(r.param(Spu2::kPitch, 0) == pitch_for(48000, 1535 * 100.0 / 128));
    }
    {  // an HD note SE of a squared-curve set: its volume is a velocity (MODHSYN 0xab34), x 128 / 127 at most 128,
       // through the curve before the port volume: at full 128^2/127 = 129; op 8 to 64, velocity 64 (64^2/127 = 32, a
       // quarter of the level; it was half, a factor after the limit)
        auto hd = make_hd();
        hd[0xd0] = 2, hd[0xf6] = 64;  // the set squared, the program's volume 64
        Snd2Rig r(hd, events({0x00, 0xb0, 7, 127}));
        r.render(400);  // (the rig's play of SE 0, a sequence with no notes, taken first)
        r.play_note_se(10);
        r.render(400);
        const unsigned vols = 64u * 127 * 127;
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == ((vols * 129 >> 14) * 0x148 >> 8));
        r.send({8u << 28 | 10u << 16 | 64u});
        r.render(400);
        CHECK(r.param(Spu2::kVolL, 0) == ((vols * 32 >> 14) * 0x148 >> 8) && r.param(Spu2::kVolR, 0) == r.param(Spu2::kVolL, 0));
    }
    {  // a sequence's volume (op 8) is MODMIDI's master (LIBSND2 0x4898 -> export 17, 0x2064): the song's CC 7 x
       // the master >> 7 (0x1218), also for the song's CC 7s after it (they replaced it: the fader was lost)
        auto hd = make_hd();
        hd[0xf6] = 64;  // the program's volume 64: under the limit
        Snd2Rig r(hd, events({0x00, 0xb0, 7, 127, 0x00, 0x90, 60, 127, 0x60, 0xb0, 7, 100}));
        r.render(400);
        const unsigned note = 64u * 127 * 127 * 127 >> 14;
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == (note * 0x148 >> 8));
        r.send({8u << 28 | 9u << 16 | 64u});
        r.render(400);
        // master 64 x 128 / 127 = 64: CC 7 127 x 128 x 64 >> 14 = 63, which MODHSYN takes as 63 x 128 / 127 = 63
        CHECK(r.param(Spu2::kVolL, 0) == ((63u * 128 * note >> 14) * 0x148 >> 8));
        r.render(4800);
        // the song's CC 7 of 100 under the same master: 100 x 128 x 64 >> 14 = 50 (it was 100, the fader ignored)
        CHECK(r.on(0) && r.param(Spu2::kVolL, 0) == ((50u * 128 * note >> 14) * 0x148 >> 8));
        r.send({8u << 28 | 9u << 16 | 127u});
        r.render(400);
        // back at 127 (master 128, unity): the song's 100 as it is (100 x 128 / 127 = 100)
        CHECK(r.param(Spu2::kVolL, 0) == ((100u * 128 * note >> 14) * 0x148 >> 8));
    }
    {  // two voices: channel 1's note (the oldest, held), channel 0's (released); channel 2's note takes the
       // released one (it took the oldest) and waits for it to be quiet before its key-on
        Snd2Rig r(make_hd(), events({0x00, 0x91, 62, 127, 0x60, 0x90, 60, 127, 0x60, 0x80, 60, 0x60, 0x92, 64, 127}));
        r.render(48000 * 35 / 100);
        CHECK(r.on(0) && r.param(Spu2::kPitch, 0) == pitch_for(48000, 200));
        CHECK(r.on(1) && r.param(Spu2::kPitch, 1) == 0x1000);
    }
}

// ---- LIBPCM: a mono 'PCM ' stream ----
static void test_pcm() {
    FakeDisc disc;
    std::vector<uint8_t> f(0x800 + 3 * 0x800, 0);
    put_le(f, 0, 0x204d4350), put_le(f, 0xc, 48000), put_le(f, 0x10, 1), put_le(f, 0x18, 3), put_le(f, 0x1c, 0x800);
    for (size_t i = 0x800; i < f.size(); i += 16) {
        f[i] = 0;
        for (int k = 2; k < 16; ++k) f[i + k] = 0x22;
    }
    disc.add("\\BGM.PCM", f);
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    PcmServer pcm(sys);
    pcm.start();
    std::vector<uint8_t> send(0x40, 0), recv(0x10, 0);
    put_le(send, 0, 0x1e51e00), put16(send, 4, 1), put16(send, 6, 0), put_le(send, 8, 0x10000), put16(send, 0xc, 4), put16(send, 0xe, 2);
    sys.call(kLibPcmRpcId, 0x10, send, recv);
    CHECK(get_le(recv, 0) != 0);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 4, 0), put_le(send, 8, static_cast<uint32_t>(f.size()));
    sys.call(kLibPcmRpcId, 0x30, send, recv);
    const uint32_t h = get_le(recv, 0);
    CHECK(static_cast<int32_t>(h) > 0);
    pcm.wait_idle();
    std::vector<int16_t> out(2 * 48000);
    sys.render(out.data(), 1600);
    CHECK(pcm.state(h) == 4);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().voice_on(1, 0));
    }
    const uint32_t status = 0x1e51e00 + (h & 15) * 0x40;
    CHECK(iop.ee32(status + 0x10) == h && iop.ee16(status + 0x14) == 4 && iop.ee32(status + 0x1c) == 3u << 11);
    // LIBPCM's volume law (0x4e40) for a stream of separate channels: the level twice (half volume: a quarter), a
    // signed pan (below 0 the phase inverted), fn 0xc0's first volume on both sides of channel 0, fn 0xd0 1 stereo.
    {
        auto rpc = [&](uint32_t fn, std::initializer_list<uint32_t> args) {
            std::fill(send.begin(), send.end(), uint8_t{0});
            size_t i = 0;
            for (uint32_t a : args) put_le(send, 4 * i++, a);
            sys.call(kLibPcmRpcId, fn, send, recv);
        };
        auto vols = [&] {
            std::lock_guard g(sys.lock());
            return std::pair<unsigned, unsigned>(sys.spu().get_param(Spu2::kVolL << 8 | 1), sys.spu().get_param(Spu2::kVolR << 8 | 1));
        };
        rpc(0xa0, {h, 0x8000, 0});
        CHECK(vols() == std::make_pair(0xfffu, 0xfffu));  // (it was 0x1fff: the level once)
        rpc(0xb0, {h, static_cast<uint32_t>(-64), 0});
        CHECK(vols() == std::make_pair(0x7001u, 0x7001u));  // -0xfff on both sides: the phase inverted
        rpc(0xb0, {h, 127, 0});
        CHECK(vols() == std::make_pair(0u, 0xfffu));
        rpc(0xc0, {h, 0x8000, 0x10000, 0});
        CHECK(vols() == std::make_pair(0u, 0x7ffu));  // channel 0 takes the first volume, on both sides
        rpc(0xd0, {0});
        CHECK(vols() == std::make_pair(0x7ffu, 0x7ffu));  // mono: the centre (0 was read as stereo)
        rpc(0xd0, {1}), rpc(0xc0, {h, 0x10000, 0, 0}), rpc(0xb0, {h, 64, 0}), rpc(0xa0, {h, 0x10000, 0});
        CHECK(vols() == std::make_pair(0x3fffu, 0x3fffu));
    }
    // Pause with no fade: held at pitch 0 and silent (its volume to 0, not left at full on a held sample); then on.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h);
    sys.call(kLibPcmRpcId, 0x60, send, recv);
    sys.render(out.data(), 1600);
    CHECK(pcm.state(h) == 3);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().get_param(Spu2::kVolL << 8 | 1) == 0 && sys.spu().get_param(Spu2::kVolR << 8 | 1) == 0);
        CHECK(sys.spu().get_param(Spu2::kPitch << 8 | 1) == 0);
    }
    sys.call(kLibPcmRpcId, 0x50, send, recv);
    CHECK(pcm.state(h) == 4);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().get_param(Spu2::kVolL << 8 | 1) == 0x3fff && sys.spu().get_param(Spu2::kPitch << 8 | 1) == 0x1000);
    }
    sys.render(out.data(), 48000);
    CHECK(pcm.state(h) == 1);
    // Played again once it has ended: from its start (the ring was started empty, past the data's end: silence).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h);
    sys.call(kLibPcmRpcId, 0x50, send, recv);
    for (int i = 0; i < 20 && pcm.state(h) != 4; ++i) {
        pcm.wait_idle();
        sys.render(out.data(), 800);
    }
    CHECK(pcm.state(h) == 4);
    {
        // The ring's first part holds the stream's first block again (not a silent one flagged as the end).
        std::lock_guard g(sys.lock());
        std::array<uint8_t, 32> ring{};
        sys.spu().read_ram(0x10000, ring);
        CHECK(ring[2] == 0x22 && ring[17] == 0 && (ring[1] & kLoopEnd) == 0);
    }
    sys.render(out.data(), 1600);
    {
        std::lock_guard g(sys.lock());
        CHECK(sys.spu().voice_on(1, 0));
    }
    sys.render(out.data(), 48000);
    CHECK(pcm.state(h) == 1);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h);
    sys.call(kLibPcmRpcId, 0x90, send, recv);
    CHECK(pcm.state(h) == -1);
}

// ---- LIBPCM: a stereo stream: each side's ring holds its own run of every block ----
static void test_pcm_stereo() {
    FakeDisc disc;
    std::vector<uint8_t> f(0x800 + 2 * 2 * 0x800, 0);
    put_le(f, 0, 0x204d4350), put_le(f, 0xc, 48000), put_le(f, 0x10, 2), put_le(f, 0x18, 2), put_le(f, 0x1c, 0x800);
    for (size_t b = 0; b < 2; ++b)
        for (size_t c = 0; c < 2; ++c)
            for (size_t i = 0; i < 0x800; i += 16)
                for (int k = 2; k < 16; ++k) f[0x800 + b * 0x1000 + c * 0x800 + i + k] = c ? 0x44 : 0x22;
    disc.add("\\ST.PCM", f);
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    PcmServer pcm(sys);
    pcm.start();
    std::vector<uint8_t> send(0x40, 0), recv(0x10, 0);
    put_le(send, 0, 0x1e51e00), put16(send, 4, 1), put16(send, 6, 0), put_le(send, 8, 0x10000), put16(send, 0xc, 4), put16(send, 0xe, 2);
    sys.call(kLibPcmRpcId, 0x10, send, recv);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 4, 0), put_le(send, 8, static_cast<uint32_t>(f.size()));
    sys.call(kLibPcmRpcId, 0x30, send, recv);
    const uint32_t h = get_le(recv, 0);
    CHECK(static_cast<int32_t>(h) > 0);
    pcm.wait_idle();
    std::vector<int16_t> out(2 * 48000);
    sys.render(out.data(), 1600);
    CHECK(pcm.state(h) == 4);
    {
        std::lock_guard g(sys.lock());
        Spu2& spu = sys.spu();
        CHECK(spu.voice_on(1, 0) && spu.voice_on(1, 1));
        const auto ram = spu.ram();
        const uint32_t ring0 = 0x10000 + (h & 15) * 2 * 0x2000, ring1 = ring0 + 0x2000;
        for (uint32_t seg = 0; seg < 2; ++seg) {  // the two blocks, each side its own run
            CHECK(ram[ring0 + seg * 0x800 + 2] == 0x22 && ram[ring1 + seg * 0x800 + 2] == 0x44);
            CHECK(ram[ring0 + seg * 0x800 + 0x7f2] == 0x22 && ram[ring1 + seg * 0x800 + 0x7f2] == 0x44);
        }
        // The data's end: both sides stop at the same line.
        CHECK((ram[ring0 + 2 * 0x800 + 1] & kLoopEnd) && (ram[ring1 + 2 * 0x800 + 1] & kLoopEnd));
    }
    sys.render(out.data(), 48000);
    CHECK(pcm.state(h) == 1);
    {
        std::lock_guard g(sys.lock());
        CHECK(!sys.spu().voice_on(1, 0) && !sys.spu().voice_on(1, 1));
    }
}

// ---- The stream worker: stop_worker runs what was posted, then drops what comes after ----
static void test_worker() {
    FakeDisc disc;
    SoundSystem sys(disc);
    std::atomic<int> ran{0};
    for (int i = 0; i < 3; ++i)
        sys.post([&ran] {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            ++ran;
        });
    sys.stop_worker();
    CHECK(ran == 3);
    CHECK(!sys.post([&ran] { ++ran; }));  // refused, and said so (a module would wait for it for ever)
    sys.stop_worker();
    CHECK(ran == 3);
}

// ---- LIBSTM ----
// LIBSTM reads the disc without the sound lock: the mixer (which takes it for every block) isn't held up by a read.
struct ProbeDisc : FakeDisc {
    SoundSystem* sys = nullptr;
    int reads = 0, lock_free = 0;
    bool read(uint32_t lba, uint64_t offset, std::span<uint8_t> bytes) override {
        if (sys) {
            ++reads;
            bool got = false;
            std::thread([&] {  // (another thread: the mixer's view)
                got = sys->lock().try_lock();
                if (got) sys->lock().unlock();
            }).join();
            lock_free += got;
        }
        return FakeDisc::read(lba, offset, bytes);
    }
};

static void test_stm_unlocked_reads() {
    ProbeDisc disc;
    disc.add("\\DATA\\X.BIN", std::vector<uint8_t>(4096, 1));
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    StmServer stm(sys);
    stm.start();
    std::vector<uint8_t> send(0x100, 0), recv(0x40, 0);
    auto rpc = [&](uint32_t fn) { sys.call(kLibStmRpcId, fn, send, recv); return get_le(recv, 0); };
    std::strcpy(reinterpret_cast<char*>(&send[8]), "cdrom0:\\DATA\\X.BIN;1");
    const uint32_t h = rpc(0x40);
    disc.sys = &sys;
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h), put_le(send, 4, 0x200000), put_le(send, 8, 1000), put_le(send, 20, 2);
    CHECK(rpc(0x70) == 1000);
    put_le(send, 4, 4), put_le(send, 8, 2);
    put_le(send, 0x10, 0x200000), put_le(send, 0x14, 64), put_le(send, 0x18, 0);
    put_le(send, 0x20, 0x200400), put_le(send, 0x24, 64), put_le(send, 0x28, 0xffffffff);
    rpc(0xd0);
    if (disc.lock_free != disc.reads) std::printf("LIBSTM: %d of %d reads with the sound lock free\n", disc.lock_free, disc.reads);
    CHECK(disc.reads == 3 && disc.lock_free == 3);
}

static void test_stm() {
    FakeDisc disc;
    std::vector<uint8_t> f(5000);
    for (size_t i = 0; i < f.size(); ++i) f[i] = static_cast<uint8_t>(i * 7);
    disc.add("\\DATA\\X.BIN", f);
    SoundSystem sys(disc);
    FakeIop iop;
    sys.set_iop(&iop);
    StmServer stm(sys);
    stm.start();
    std::vector<uint8_t> send(0x100, 0), recv(0x40, 0);
    auto rpc = [&](uint32_t fn) { sys.call(kLibStmRpcId, fn, send, recv); return get_le(recv, 0); };
    put_le(send, 0, 0x21e51400);
    rpc(0x10);
    std::fill(send.begin(), send.end(), uint8_t{0});
    std::strcpy(reinterpret_cast<char*>(&send[8]), "cdrom0:\\DATA\\X.BIN;1");
    const uint32_t h = rpc(0x40);
    const uint32_t rec = 0x1e51440 + (h & 15) * 64;  // the stream's record, after the module's 64 bytes
    CHECK(static_cast<int32_t>(h) > 0 && iop.ee32(rec) == h && iop.ee32(rec + 4) == 5000);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h), put_le(send, 4, 0x200000), put_le(send, 8, 100), put_le(send, 12, 0x300000), put_le(send, 20, 6);
    CHECK(rpc(0x70) == 100 && std::memcmp(&iop.ee[0x200000], f.data(), 100) == 0 && get_le(recv, 4) == 0);
    CHECK(iop.ee32(rec + 0x14) == 6 && iop.ee32(rec + 8) == 100 && iop.ee32(0x300000) == 0);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h), put_le(send, 4, 4990), put_le(send, 8, 0);
    CHECK(rpc(0x60) == 4990);
    put_le(send, 4, 0x200000), put_le(send, 8, 100), put_le(send, 12, 0), put_le(send, 20, 8);
    CHECK(rpc(0x70) == 10 && iop.ee[0x200000] == f[4990]);
    // A scatter read: {handle, number, count, 0, {buffer, size, -1, 0} x count} from the position (0 again).
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, h), put_le(send, 8, 0);
    rpc(0x60);
    put_le(send, 4, 10), put_le(send, 8, 2);
    put_le(send, 0x10, 0x200000), put_le(send, 0x14, 64), put_le(send, 0x18, 0xffffffff);
    put_le(send, 0x20, 0x200400), put_le(send, 0x24, 128), put_le(send, 0x28, 0xffffffff);
    CHECK(rpc(0xd0) == 0 && iop.ee32(rec + 0x14) == 10 && iop.ee32(rec + 8) == 192);
    CHECK(std::memcmp(&iop.ee[0x200000], f.data(), 64) == 0 && std::memcmp(&iop.ee[0x200400], f.data() + 64, 128) == 0);
    // With file offsets (the EE's mode 1).
    put_le(send, 4, 12), put_le(send, 8, 1);
    put_le(send, 0x10, 0x200800), put_le(send, 0x14, 64), put_le(send, 0x18, 0x1000);
    CHECK(rpc(0xd0) == 0 && iop.ee32(rec + 0x14) == 12 && std::memcmp(&iop.ee[0x200800], f.data() + 0x1000, 64) == 0);
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 0x10000);
    CHECK(rpc(0x20) != 0);
    put_le(send, 0, h);
    rpc(0x30);
    CHECK(stm.stream(h) == nullptr && iop.ee32(rec) == 0);
}

// ---- The mixer thread on a null device ----
// Waits up to two seconds for the mixer thread to show a change (a busy CI machine can take far longer than a
// block or two); true once it does.
template <class Done>
static bool settles(Done done) {
    for (int i = 0; i < 400; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
}

// SSD's bank load handed to the IOP's host thread (SoundIop::host_then): the handle is taken at the call, in order with
// a stream opened meanwhile; the bank is in sound memory and the handle in the answer only once the work has run.
struct HeldIop : FakeIop {
    std::function<bool()> work;
    std::function<void(std::span<uint8_t>, bool)> after;
    void host_then(std::span<uint8_t>, std::function<bool()> w, std::function<void(std::span<uint8_t>, bool)> a) override {
        work = std::move(w), after = std::move(a);
    }
};

static void test_ssd_host_load() {
    FakeDisc disc;
    std::vector<uint8_t> vac(16 + 0x50 + 32, 0);
    std::memcpy(vac.data(), "VACp", 4);
    put_le(vac, 4, 0x50), put_le(vac, 8, 32), put_le(vac, 12, 1);
    std::memcpy(&vac[16], "VAGp", 4);
    put_be(vac, 16 + 0x0c, 32), put_be(vac, 16 + 0x10, 48000);
    for (int i = 0; i < 32; ++i) vac[16 + 0x50 + i] = static_cast<uint8_t>(0x40 + i);
    disc.add("\\SOUND\\SE.VAC", vac);
    std::vector<uint8_t> not_vac(64, 0x11);
    disc.add("\\SOUND\\BAD.VAC", not_vac);
    disc.add("\\SOUND\\BGM.INF", std::vector<uint8_t>(4096, 0));
    SoundSystem sys(disc);
    HeldIop held;
    sys.set_iop(&held);
    SsdServer ssd(sys);
    ssd.start();
    std::vector<uint8_t> send(0x80, 0), recv(16, 0);
    auto rpc = [&](uint32_t fn) {
        std::fill(recv.begin(), recv.end(), uint8_t{0});
        sys.call(kSsdRpcId, fn, send, recv);
        return get_le(recv, 0);
    };
    put_le(send, 0, 0xffffffff), put_le(send, 4, 0);
    std::strcpy(reinterpret_cast<char*>(&send[8]), "cdrom0:\\SOUND\\SE.VAC;1");
    CHECK(rpc(0x300) == 0 && held.work && held.after);  // nothing in the answer yet
    // A stream opened before the bank is in takes the next handle.
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 8, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[0x10]), "\\SOUND\\BGM.INF");
    const uint32_t stream = rpc(0x2000);
    CHECK(stream != 0);
    CHECK(held.work());
    std::vector<uint8_t> answer(4, 0);
    held.after(answer, true);
    const uint32_t bank = get_le(answer, 0);
    CHECK(bank != 0 && stream == bank + 0x100);
    const auto* v = ssd.vac(bank);
    CHECK(v && v->entries.size() == 1 && v->entries[0].pitch == 0x1000);
    if (v) {
        std::lock_guard g(sys.lock());
        uint8_t first[4] = {};
        sys.spu().read_ram(v->base, first);
        CHECK(first[0] == 0x40 && first[3] == 0x43);
    }
    // A file that isn't a bank: the work says so (the answer would stop the game with its message), nothing is added.
    held.work = {}, held.after = {};
    std::fill(send.begin(), send.end(), uint8_t{0});
    put_le(send, 0, 0xffffffff);
    std::strcpy(reinterpret_cast<char*>(&send[8]), "\\SOUND\\BAD.VAC");
    rpc(0x300);
    CHECK(held.work && !held.work());
    // A missing file is answered at once with 0, nothing handed over.
    held.work = {}, held.after = {};
    std::strcpy(reinterpret_cast<char*>(&send[8]), "\\SOUND\\NONE.VAC");
    std::fill(recv.begin(), recv.end(), uint8_t{0xff});
    sys.call(kSsdRpcId, 0x300, send, recv);
    CHECK(get_le(recv, 0) == 0 && !held.work);
    ssd.wait_idle();
}

// The mixer's deadlines (SoundOutput::stats): a block the game's sound took 90 ms to make leaves the null card short
// (an underrun, frames missing) and shows as a late wake of that much less what was queued (up to some 50 ms on a busy
// computer, where the output has raised it).
static void test_output_deadlines() {
    using namespace std::chrono_literals;
    auto state = std::make_shared<NullSinkState>();
    std::atomic<int> stall{0};
    SoundOutput out([&](int16_t* lr, size_t n) {
        for (size_t i = 0; i < n; ++i) lr[2 * i] = lr[2 * i + 1] = 0;
        if (stall.exchange(0) == 1) std::this_thread::sleep_for(90ms);
    }, make_null_sink(state, 512), OutputSettings{});
    CHECK(settles([&] { return out.blocks() >= 8; }));
    const auto counted = [](const SoundOutput::Stats& s) {
        return s.underruns >= 1 && s.card_pulls > 0 && s.short_frames >= 512 &&
               ((s.latest_ns >= 25'000'000 && s.late_wakes >= 1) || s.resyncs >= 1);
    };
    // (A computer that stretches the 90 ms past 100 has the pacer start its schedule again from now: a resync, no late
    // wake.) The block is held up again, 20 times at most, until one of them is counted as it should be.
    for (int tries = 0; tries < 20 && !counted(out.stats()); ++tries) {
        stall = 1;
        CHECK(settles([&] { return stall == 0; }));
        const uint64_t from = out.blocks();
        CHECK(settles([&] { return counted(out.stats()) || out.blocks() >= from + 8; }));
    }
    CHECK(settles([&] { return out.blocks() >= 30; }));
    const SoundOutput::Stats s = out.stats();
    CHECK(counted(s));
    if (!counted(s))
        std::fprintf(stderr, "resyncs %llu, pulls %llu, underruns %llu, short %llu frames, latest %.1f ms, late wakes %llu\n", static_cast<unsigned long long>(s.resyncs), static_cast<unsigned long long>(s.card_pulls),
                     static_cast<unsigned long long>(s.underruns), static_cast<unsigned long long>(s.short_frames), static_cast<double>(s.latest_ns) / 1e6,
                     static_cast<unsigned long long>(s.late_wakes));
    CHECK(s.blocks >= 30 && s.blocks <= out.blocks());
}

// Stopped while the game's sound can't be made (its lock held by a thread that waits for the disc): said so, not waited for.
static void test_output_stuck() {
    using namespace std::chrono_literals;
    std::atomic<bool> in{false}, go{false};
    SoundOutput out([&](int16_t* lr, size_t n) {
        std::fill(lr, lr + 2 * n, int16_t{0});
        for (in = true; !go;) std::this_thread::sleep_for(1ms);
    }, make_null_sink(std::make_shared<NullSinkState>(), 512), OutputSettings{});
    CHECK(settles([&] { return in.load(); }));
    CHECK(!out.stop_within(30ms));
    go = true;
    CHECK(out.stop_within(10s));
}

static void test_output() {
    using namespace std::chrono_literals;
    auto state = std::make_shared<NullSinkState>();
    std::atomic<uint64_t> made{0};
    SoundOutput out([&](int16_t* lr, size_t n) {
        for (size_t i = 0; i < n; ++i) lr[2 * i] = 1000, lr[2 * i + 1] = 0;
        made += n;
    }, make_null_sink(state, 512), OutputSettings{});
    // Blocks at the card's pace: 187.5 a second (the pacer trims by up to 25%), whatever the host's load.
    for (int i = 0; i < 200 && out.blocks() < 4; ++i) std::this_thread::sleep_for(10ms);
    // 40 to 110 blocks in 400 ms (100 to 275 a second), against the time that really passed: the sleep can last far
    // longer on a computer busy with builds, and a fixed 110 failed then. Each bound uses the span that is hardest
    // for it (the reads of the block count bracketed by the clock's).
    const auto before_b0 = std::chrono::steady_clock::now();
    const uint64_t b0 = out.blocks();
    const auto after_b0 = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(400ms);
    const auto before_b = std::chrono::steady_clock::now();
    const uint64_t b = out.blocks();
    const auto after_b = std::chrono::steady_clock::now();
    const double shortest_s = std::chrono::duration<double>(before_b - after_b0).count();
    const double longest_s = std::chrono::duration<double>(after_b - before_b0).count();
    CHECK(double(b - b0) >= 100.0 * shortest_s && double(b - b0) <= 275.0 * longest_s);
    CHECK(state->last_left == 1000 && state->last_right == 0 && made >= b * 256);
    out.set_settings({50, false, true});
    out.set_focused(false);
    CHECK(settles([&] {
        return state->last_left == 500 && state->last_right == 500 && state->volume == 50 && state->muted;
    }));
    out.set_focused(true);
    CHECK(settles([&] { return !state->muted; }));
    CHECK(state->balance == 0 && !state->night);
    out.set_settings({50, true, false, true, -40, true});  // muted by the player, the volume kept; the balance and night mode
    CHECK(settles([&] { return state->muted && state->volume == 50 && state->balance == -40 && state->night && state->last_left == 1000 && state->last_right == 0; }));
    out.choose_device("Headphones");
    CHECK(settles([&] { return state->devices == 1; }));
    out.choose_device("Headphones");  // (as every pass of the window's loop says it)
    out.set_settings({50, false, true});
    CHECK(settles([&] { return !state->muted && state->balance == 0 && !state->night; }));
    tokyobus::request_pause(true);
    CHECK(settles([] { return tokyobus::held_at(tokyobus::HoldPoint::sound); }));
    CHECK(state->devices == 1);
    const uint64_t held = out.blocks();
    std::this_thread::sleep_for(50ms);
    CHECK(out.blocks() == held && tokyobus::held_at(tokyobus::HoldPoint::sound) && state->fades > 0);
    tokyobus::request_pause(false);
    CHECK(settles([&] { return out.blocks() > held; }));
}

// Damaged data stops with a message (run as `tokyobus_sound_test --fatal <case>`; ctest matches the message).
static int fatal_case(const std::string& name) {
    if (name == "hd-wrapped-offset") {
        auto hd = make_hd();
        put_le(hd, 0x60, 0xffffffc0);  // Vagi at 0x50: 0x50 + this wraps 32 bits to 0x10, inside the bank
        (void)HdBank::parse(hd);
    } else if (name == "voice-24") {
        Spu2 spu;
        spu.set_param(static_cast<uint16_t>(25 << 1), 0x3fff);  // voice 25: was voice 1's volume
    } else if (name == "huge-vac") {
        FakeDisc disc;
        disc.add("\\SE.VAC", std::vector<uint8_t>(16, 0));
        SoundSystem sys(disc);
        SsdServer ssd(sys);
        ssd.start();
        std::vector<uint8_t> send(0x80, 0), recv(16, 0);
        put_le(send, 0, 0), put_le(send, 4, 0xf0000000);  // a given LBA with a size of 3.75 GiB
        sys.call(kSsdRpcId, 0x300, send, recv);
    } else {
        std::printf("no fatal case \"%s\"\n", name.c_str());
        return 2;
    }
    std::printf("fatal case \"%s\" did not stop\n", name.c_str());
    return 1;
}

int main(int argc, char** argv) {
    if (argc > 2 && std::string(argv[1]) == "--fatal") return fatal_case(argv[2]);
    std::printf("%s\n", "adpcm"), std::fflush(stdout), test_adpcm();
    std::printf("%s\n", "gauss"), std::fflush(stdout), test_gauss();
    std::printf("%s\n", "envelope"), std::fflush(stdout), test_envelope();
    std::printf("%s\n", "voice"), std::fflush(stdout), test_voice();
    std::printf("%s\n", "key order"), std::fflush(stdout), test_key_order();
    std::printf("%s\n", "pitch cap"), std::fflush(stdout), test_pitch_cap();
    std::printf("%s\n", "reverb area"), std::fflush(stdout), test_reverb_area();
    std::printf("%s\n", "input"), std::fflush(stdout), test_input();
    std::printf("%s\n", "noise"), std::fflush(stdout), test_noise();
    std::printf("%s\n", "core mix"), std::fflush(stdout), test_core_mix();
    std::printf("%s\n", "ssd"), std::fflush(stdout), test_ssd();
    std::printf("%s\n", "reverb"), std::fflush(stdout), test_reverb();
    std::printf("%s\n", "hd/sq"), std::fflush(stdout), test_hd_sq();
    std::printf("%s\n", "libsnd2"), std::fflush(stdout), test_snd2();
    std::printf("%s\n", "libsnd2 port fader"), std::fflush(stdout), test_snd2_port_fader();
    std::printf("%s\n", "libsnd2 sends"), std::fflush(stdout);
    test_snd2_sends(0x03, 0, true, false), test_snd2_sends(0x0f, 0, true, true);
    test_snd2_sends(0x0c, 0, false, true), test_snd2_sends(0x23, 1, true, false);
    std::printf("%s\n", "libsnd2 notes"), std::fflush(stdout), test_snd2_notes();
    std::printf("%s\n", "libpcm"), std::fflush(stdout), test_pcm();
    std::printf("%s\n", "libpcm stereo"), std::fflush(stdout), test_pcm_stereo();
    std::printf("%s\n", "libstm"), std::fflush(stdout), test_stm();
    std::printf("%s\n", "libstm unlocked reads"), std::fflush(stdout), test_stm_unlocked_reads();
    std::printf("%s\n", "worker"), std::fflush(stdout), test_worker();
    std::printf("%s\n", "ssd host load"), std::fflush(stdout), test_ssd_host_load();
    std::printf("%s\n", "output"), std::fflush(stdout), test_output();
    std::printf("%s\n", "output deadlines"), std::fflush(stdout), test_output_deadlines();
    std::printf("%s\n", "output stuck"), std::fflush(stdout), test_output_stuck();
    std::printf(failures ? "%d failures\n" : "sound tests passed\n", failures);
    return failures ? 1 : 0;
}
