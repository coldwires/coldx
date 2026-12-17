// Many batches a frame, for many frames: 256 Begin/End pairs a frame, every other one with
// an effect whose parameters differ from batch to batch, across four textures and one made
// new every frame (and dropped at its end, so a new one may take its address). Every cell
// of the last frame must be what its own batch drew. Guards a backend that reuses buffers
// and bind groups across draws and frames.

#include <coldx/coldx.h>

#include <cmath>
#include <cstdlib>

#include "headless.h"

#include "compiled/flash.h"
#include "cpu_effects.h"

using namespace coldx;
using namespace coldx_test;

namespace {

constexpr int Cells = 16;    // a side
constexpr int CellSize = 4;  // pixels
constexpr int Frames = 120;

const Color Solid[4] = {Color(200, 40, 40), Color(40, 200, 40), Color(40, 40, 200), Color(200, 200, 40)};
const Color FlashTo(255, 255, 255);

// What flash.hlsl makes of an opaque texel: the texel moved toward FlashTo by amount.
Color Flashed(Color c, float amount) {
    auto channel = [amount](std::uint8_t from, std::uint8_t to) {
        return static_cast<std::uint8_t>(std::lround(from + (to - from) * amount));
    };
    return Color(channel(c.r, FlashTo.r), channel(c.g, FlashTo.g), channel(c.b, FlashTo.b), 255);
}

float AmountOf(int cell) { return static_cast<float>(cell % 7) / 8.0f; }

bool Near(Color a, Color b) {
    return std::abs(a.r - b.r) <= 1 && std::abs(a.g - b.g) <= 1 && std::abs(a.b - b.b) <= 1 && std::abs(a.a - b.a) <= 1;
}

} // namespace

int main() {
    examples::RegisterExampleCpuEffects();  // used only on the CPU renderer
    Scene scene(Cells * CellSize, Cells * CellSize);
    Effect flash;
    int frame = 0;
    Color fresh;  // the last frame's new texture's colour
    scene.load = [&](Scene& s) {
        for (Color c : Solid) s.AddTexture(1, 1, {c});
        flash = Effect::FromMemory(s.Graphics(), effects::flash, sizeof(effects::flash), "flash");
        CHECK(!flash.IsEmpty());
        flash.Set("Color", FlashTo);
    };
    scene.draw = [&](Scene& s) {
        ++frame;
        s.Graphics().Clear(Color::Black);
        fresh = Color(static_cast<std::uint8_t>(frame * 37 % 256), 100, 180);
        const Texture2D made = Texture2D::FromPixels(s.Graphics(), 1, 1, &fresh);
        for (int cell = 0; cell < Cells * Cells; ++cell) {
            const Rectangle at((cell % Cells) * CellSize, (cell / Cells) * CellSize, CellSize, CellSize);
            const Texture2D& texture = cell == 0 ? made : s.textures[cell % 4];
            const bool effect = cell % 2 == 1;
            if (effect) flash.Set("Amount", AmountOf(cell));
            s.batch.Begin(SpriteSortMode::Deferred, BlendState::Opaque, SamplerState::PointClamp, effect ? flash : Effect());
            s.batch.Draw(texture, at, Color::White);
            s.batch.End();
        }
    };
    const Frame f = RunAndCapture(scene, "batches", Frames);
    CHECK(f.Valid());
    CHECK(frame == Frames);
    int wrong = 0;
    for (int cell = 0; f.Valid() && cell < Cells * Cells; ++cell) {
        const Color base = cell == 0 ? fresh : Solid[cell % 4];
        const Color expected = cell % 2 == 1 ? Flashed(base, AmountOf(cell)) : base;
        const int x = (cell % Cells) * CellSize, y = (cell / Cells) * CellSize;
        for (int py = y; py < y + CellSize; ++py)
            for (int px = x; px < x + CellSize; ++px)
                if (!Near(f.At(px, py), expected)) {
                    if (wrong++ < 5) {
                        const Color got = f.At(px, py);
                        std::printf("cell %d at (%d, %d): %d %d %d %d, expected %d %d %d %d\n", cell, px, py, got.r, got.g, got.b,
                                    got.a, expected.r, expected.g, expected.b, expected.a);
                    }
                }
    }
    CHECK(wrong == 0);
    return CheckResult();
}
