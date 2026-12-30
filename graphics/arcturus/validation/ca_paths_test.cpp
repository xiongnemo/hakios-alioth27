// The plug-in's map of CoreAnimation's path mask (plugin/ca_paths.c): that path_blit and path_clear cut to it still cover
// every pixel the edges' quads covered, and that the map empties where they wrote 0. The quads and rectangles are made
// as QuartzCore's vertex functions read them (ca_paths.h), on a 828 x 1792 target like the phone's screen, and drawn
// here by pixel centres, as the rasterizer draws them.
#include <cstring>
#include <random>
#include <vector>

#include "test.hpp"
#include "arcturus-engine/cover.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "fixtures/tri_flat_vs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"

#include "../runtime/ca_paths.c"
#include "../runtime/gmem_heavy.h"

namespace {

constexpr unsigned kW = 828, kH = 1792;

// CoreAnimation's matrix for a layer drawn in pixels: x 0..W to -1..1, y 0..H to 1..-1 (column-major float4x4)
struct Matrix {
    float m[16] = {};
    Matrix() {
        m[0] = 2.0f / kW, m[5] = -2.0f / kH, m[10] = 1, m[12] = -1, m[13] = 1, m[15] = 1;
    }
};

struct Rect {   // AxisAlignedRect
    float min[2], max[2];
    uint16_t colour[4];
};
static_assert(sizeof(Rect) == 24, "AxisAlignedRect is 24 bytes");

struct PathRect {
    float x0, y0, x1, y1, sign;
};
static_assert(sizeof(PathRect) == 20, "PathRect is 20 bytes");

struct PathCubic {
    float sign, right;
    float p[4][2];
};
static_assert(sizeof(PathCubic) == 40, "PathCubic is 40 bytes");

const ca_paths_viewport kScreen = {0, 0, double(kW), double(kH)};
const float kPad[4] = {float(kW), float(kH), 2.0f / kW, 2.0f / kH};   // (one pixel's padding, in clip space)

// CoreAnimation's bands for path_blit: the whole screen in 13 rows
std::vector<Rect> screenBands() {
    std::vector<Rect> r;
    for (unsigned i = 0; i < 13; i++) {
        Rect b{};
        b.min[0] = 0, b.max[0] = kW;
        b.min[1] = float(kH) * i / 13, b.max[1] = float(kH) * (i + 1) / 13;
        b.colour[0] = uint16_t(i + 1);
        r.push_back(b);
    }
    return r;
}

// which pixels a set of rectangles (in pixels, through the matrix) covers, by pixel centres
std::vector<uint8_t> raster(const std::vector<Rect>& rects, const Matrix& M) {
    std::vector<uint8_t> px(size_t(kW) * kH, 0);
    for (const Rect& r : rects) {
        double x0, x1, y0, y1;
        rect_px(&kScreen, M.m, reinterpret_cast<const float*>(&r), &x0, &x1, &y0, &y1);
        for (unsigned y = 0; y < kH; y++) {
            if (!(y + 0.5 >= y0 && y + 0.5 < y1)) continue;
            for (unsigned x = 0; x < kW; x++) {
                if (x + 0.5 >= x0 && x + 0.5 < x1) px[size_t(y) * kW + x] = 1;
            }
        }
    }
    return px;
}

std::vector<Rect> cut(const ca_paths_map& map, const std::vector<Rect>& rects, const Matrix& M) {
    std::vector<Rect> out(512);
    const int n = ca_paths_cut(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(rects.data()), unsigned(rects.size()),
                               reinterpret_cast<uint8_t*>(out.data()), 512);
    CHECK(n >= 0);
    out.resize(n < 0 ? 0 : size_t(n));
    return out;
}

}  // namespace

// a pass that clears its mask starts with nothing to blit: path_clear and path_blit are not drawn at all
TEST(ca_paths_a_cleared_mask_needs_no_blit) {
    ca_paths_map map{};
    CHECK(ca_paths_begin(&map, kW, kH, 1) == 1);
    CHECK(cut(map, screenBands(), Matrix()).empty());
    ca_paths_end(&map);
}

// a pass that loads its mask starts with every column: path_clear goes over the whole screen, and after it nothing is left
TEST(ca_paths_a_loaded_mask_is_cleared_whole_then_never_again) {
    ca_paths_map map{};
    const Matrix M;
    const std::vector<Rect> bands = screenBands();
    CHECK(ca_paths_begin(&map, kW, kH, 0) == 1);
    const std::vector<Rect> first = cut(map, bands, M);
    CHECK(raster(first, M) == raster(bands, M));
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(bands.data()), unsigned(bands.size()), nullptr);
    CHECK(cut(map, bands, M).empty());
    ca_paths_end(&map);
}

// every pixel an edge's quad covers is under the cut blit, the colour of each band kept; and what the cut leaves out is
// most of the screen. Then the blit's zeroes empty the map, the stripe's edges reaching both sides of the screen.
TEST(ca_paths_a_stripe_is_blitted_where_its_edges_went) {
    ca_paths_map map{};
    const Matrix M;
    CHECK(ca_paths_begin(&map, kW, kH, 1) == 1);
    // a diagonal stripe as the wallpaper's: its two edges as runs of row quads from -40 to 868 across, 120 rows apart
    std::vector<PathRect> edges;
    for (int y = 600; y < 1500; y += 4) {
        const float x = float(868 - (y - 600));
        edges.push_back(PathRect{x - 4, float(y), 868, float(y + 4), 1});
        edges.push_back(PathRect{x + 116, float(y + 120), 868, float(y + 124), -1});
    }
    CHECK(ca_paths_cover(&map, CA_PATH_RECT, 0, &kScreen, M.m, kPad, reinterpret_cast<const uint8_t*>(edges.data()),
                         edges.size() * sizeof(PathRect), unsigned(edges.size()), 0) == 1);
    const std::vector<Rect> bands = screenBands();
    const std::vector<Rect> blit = cut(map, bands, M);
    CHECK(!blit.empty());
    const std::vector<uint8_t> drawn = raster(blit, M);
    // the quads, padded one pixel up and down as path_rect_vert pads them
    size_t missed = 0, covered = 0;
    for (const PathRect& e : edges) {
        for (unsigned y = 0; y < kH; y++) {
            if (!(y + 0.5 >= e.y0 - 1 && y + 0.5 < e.y1 + 1)) continue;
            for (unsigned x = 0; x < kW; x++) {
                if (x + 0.5 >= e.x0 && x + 0.5 < e.x1) missed += drawn[size_t(y) * kW + x] == 0;
            }
        }
    }
    for (uint8_t d : drawn) covered += d;
    CHECK(missed == 0);
    CHECK(covered < size_t(kW) * kH * 7 / 10);
    // each piece keeps its band's colour
    for (const Rect& r : blit) {
        bool found = false;
        for (const Rect& b : bands) {
            if (r.colour[0] == b.colour[0] && r.min[1] >= b.min[1] - 0.01f && r.max[1] <= b.max[1] + 0.01f) found = true;
        }
        CHECK(found);
    }
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(blit.data()), unsigned(blit.size()), nullptr);
    CHECK(cut(map, bands, M).empty());
    ca_paths_end(&map);
}

// a cubic's pieces cover from their left end to the right extent: random cubics, every pixel of every piece's quad under
// the cut blit
TEST(ca_paths_cubics_are_blitted_where_their_pieces_went) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-50, 900), v(-50, 1850);
    for (unsigned shift : {1u, 3u}) {
        ca_paths_map map{};
        const Matrix M;
        CHECK(ca_paths_begin(&map, kW, kH, 1) == 1);
        std::vector<PathCubic> cubics;
        for (int i = 0; i < 6; i++) {
            // a Bezier curve's four points in the power basis the vertex function evaluates
            float P[4][2];
            for (auto& p : P) p[0] = u(rng), p[1] = v(rng);
            PathCubic c{};
            c.sign = 1, c.right = 900;
            for (int k = 0; k < 2; k++) {
                c.p[0][k] = -P[0][k] + 3 * P[1][k] - 3 * P[2][k] + P[3][k];
                c.p[1][k] = 3 * P[0][k] - 6 * P[1][k] + 3 * P[2][k];
                c.p[2][k] = -3 * P[0][k] + 3 * P[1][k];
                c.p[3][k] = P[0][k];
            }
            cubics.push_back(c);
        }
        const unsigned instances = unsigned(cubics.size()) << shift;
        CHECK(ca_paths_cover(&map, CA_PATH_CUBIC, shift, &kScreen, M.m, kPad, reinterpret_cast<const uint8_t*>(cubics.data()),
                             cubics.size() * sizeof(PathCubic), instances, 0) == 1);
        const std::vector<uint8_t> drawn = raster(cut(map, screenBands(), M), M);
        size_t missed = 0;
        for (unsigned i = 0; i < instances; i++) {
            const PathCubic& c = cubics[i >> shift];
            double ex[2], ey[2];
            for (int k = 0; k < 2; k++) {
                const double t = double((i & ((1u << shift) - 1)) + k) / double(1u << shift);
                ex[k] = ((c.p[0][0] * t + c.p[1][0]) * t + c.p[2][0]) * t + c.p[3][0];
                ey[k] = ((c.p[0][1] * t + c.p[1][1]) * t + c.p[2][1]) * t + c.p[3][1];
            }
            const double x0 = std::min(ex[0], ex[1]) - 1, x1 = c.right, y0 = std::min(ey[0], ey[1]) - 1, y1 = std::max(ey[0], ey[1]) + 1;
            for (unsigned y = 0; y < kH; y++) {
                if (!(y + 0.5 >= y0 && y + 0.5 < y1)) continue;
                for (unsigned x = 0; x < kW; x++) {
                    if (x + 0.5 >= x0 && x + 0.5 < x1) missed += drawn[size_t(y) * kW + x] == 0;
                }
            }
        }
        CHECK(missed == 0);
        ca_paths_end(&map);
    }
}

// the last band of a target whose height is not a multiple of the band's (1790) empties with the rows it has
TEST(ca_paths_the_last_short_band_empties) {
    ca_paths_map map{};
    const Matrix M;
    CHECK(ca_paths_begin(&map, kW, kH - 2, 0) == 1);
    std::vector<Rect> bands = screenBands();
    bands.back().max[1] = kH - 2;
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(bands.data()), unsigned(bands.size()), nullptr);
    CHECK(cut(map, screenBands(), M).empty());
    ca_paths_end(&map);
}

// what the map cannot follow is drawn as it is: a matrix that turns the rectangles; and a scissor keeps the zeroes in
TEST(ca_paths_a_turned_matrix_and_a_scissor) {
    ca_paths_map map{};
    Matrix M;
    CHECK(ca_paths_begin(&map, kW, kH, 0) == 1);
    const std::vector<Rect> bands = screenBands();
    Matrix turned;
    turned.m[4] = 0.001f;
    uint8_t out[24 * 64];
    CHECK(ca_paths_cut(&map, &kScreen, turned.m, reinterpret_cast<const uint8_t*>(bands.data()), unsigned(bands.size()), out, 64) == -1);
    // zeroed under a scissor of the top half: the bottom half is still to clear
    const unsigned scissor[4] = {0, 0, kW, kH / 2};
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(bands.data()), unsigned(bands.size()), scissor);
    const std::vector<uint8_t> left = raster(cut(map, bands, M), M);
    CHECK(left[size_t(10) * kW + 10] == 0);
    CHECK(left[size_t(kH - 10) * kW + 10] == 1);
    ca_paths_end(&map);
}

// CoreAnimation's bands of one path meet a hundred-thousandth of a pixel apart after its matrix (137.846150 and 137.846161
// on the phone): no row's centre falls between them, so the mask under them is all 0 after a path_clear over them
TEST(ca_paths_bands_that_almost_meet_still_zero_the_mask) {
    ca_paths_map map{};
    const Matrix M;
    CHECK(ca_paths_begin(&map, kW, kH, 0) == 1);
    std::vector<Rect> bands = screenBands();
    for (size_t i = 0; i + 1 < bands.size(); i++) bands[i].max[1] -= 0.0001f;
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(bands.data()), unsigned(bands.size()), nullptr);
    CHECK(cut(map, screenBands(), M).empty());
    ca_paths_end(&map);
}

// rectangles that cover a row only together -- pieces side by side, meeting at fractions of a pixel -- zero the mask
// under them all the same
TEST(ca_paths_pieces_side_by_side_zero_the_mask) {
    ca_paths_map map{};
    const Matrix M;
    CHECK(ca_paths_begin(&map, kW, kH, 0) == 1);
    std::vector<Rect> pieces;
    const float cols[] = {0, 211.3f, 470.75f, 828};
    for (unsigned r = 0; r < 4; r++) {
        for (unsigned c = 0; c < 3; c++) {
            Rect p{};
            p.min[0] = cols[c], p.max[0] = cols[c + 1] - (c < 2 ? 0.00005f : 0);
            p.min[1] = float(kH) * r / 4, p.max[1] = float(kH) * (r + 1) / 4;
            pieces.push_back(p);
        }
    }
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(pieces.data()), unsigned(pieces.size()), nullptr);
    CHECK(cut(map, screenBands(), M).empty());
    // one piece missing: its pixels are still to clear, and only the bands it was in
    ca_paths_fill(&map);
    pieces.erase(pieces.begin() + 4);   // (row 1, column 1)
    ca_paths_zeroed(&map, &kScreen, M.m, reinterpret_cast<const uint8_t*>(pieces.data()), unsigned(pieces.size()), nullptr);
    const std::vector<uint8_t> left = raster(cut(map, screenBands(), M), M);
    CHECK(left[size_t(kH * 3 / 8) * kW + 300] == 1);
    CHECK(left[size_t(kH / 8) * kW + 300] == 0);
    CHECK(left[size_t(kH * 7 / 8) * kW + 300] == 0);
    ca_paths_end(&map);
}

TEST(cover_defaults_only_to_compositor_and_takes_an_explicit_process) {
    constexpr uint32_t gpu = 0x06050002;
    CHECK(hm_cover_requested(gpu, "backboardd", "x=1 metal_cover=backboardd", nullptr));
    CHECK(!hm_cover_requested(0x06030500, "backboardd", "metal_cover=backboardd", nullptr));
    CHECK(hm_cover_requested(gpu, "SpringBoard", "metal_cover=SpringBoard", nullptr));
    CHECK(hm_cover_requested(gpu, "backboardd", "", "metal_cover=0"));
    CHECK(!hm_cover_requested(gpu, nullptr, "metal_cover=ArcFetch", nullptr));
    for (const char* args : {"metal_cover", "metal_cover=", "metal_cover=0",
                             "metal_cover=backboardd2", "metal_cover=ArcFetch", "metal_cover=1,2",
                             "metal_cover=backboardd metal_cover=backboardd"}) {
        CHECK(!hm_cover_requested(gpu, "backboardd", args, nullptr));
    }
}

TEST(cover_part_follows_cover_and_has_a_separate_opt_out) {
    auto part = [](const char* name, const char* args, const char* own = nullptr) {
        const bool cover = hm_cover_requested(0x06050002, name, args, own);
        return hm_cover_part_requested(name, args, own, cover);
    };
    CHECK(part("backboardd", ""));
    CHECK(part("backboardd", "metal_cover=backboardd"));
    CHECK(part("backboardd", "xmetal_cover=0 xmetal_cover_part=0"));
    CHECK(!part("backboardd", "metal_cover_part=0"));
    CHECK(!part("backboardd", "metal_cover=0 metal_cover_part=1"));
    CHECK(!part("backboardd", "metal_cover_part=0 metal_cover_part=1"));
    CHECK(!part("SpringBoard", "metal_cover_part=1"));
    CHECK(part("SpringBoard", "metal_cover=SpringBoard"));
    CHECK(part("backboardd", "", "metal_cover_part=0"));
    CHECK(!part("ArcFetch", "metal_cover=ArcFetch", "metal_cover_part=0"));
    CHECK(part("ArcFetch", "metal_cover_part=0", "metal_cover=ArcFetch metal_cover_part=1"));
    CHECK(!part("ArcFetch", "metal_cover=ArcFetch", "metal_cover=0 metal_cover_part=1"));
}

TEST(cover_arcfetch_control_selects_only_the_counters) {
    constexpr uint32_t gpu = 0x06050002;
    const char* on = "metal_fb=gmem:ArcFetch metal_cover=ArcFetch";
    const char* off = "metal_fb=gmem:ArcFetch metal_cover=0";
    const char* twice = "metal_cover=0 metal_cover=ArcFetch";
    CHECK(hm_cover_requested(gpu, "ArcFetch", "", on));
    CHECK(hm_cover_requested(gpu, "ArcFetch", on, nullptr));
    CHECK(!hm_cover_requested(gpu, "ArcFetch", on, off));
    CHECK(!hm_cover_requested(gpu, "ArcFetch", on, twice));
    CHECK(hm_cover_requested(gpu, "ArcFetch", "", "metal_cover=1"));
    CHECK(hm_cover_probe_requested(gpu, "ArcFetch", on, true));
    CHECK(hm_cover_probe_requested(gpu, "ArcFetch", off, false));
    CHECK(!hm_cover_probe_requested(gpu, "ArcFetch", nullptr, false));
    CHECK(!hm_cover_probe_requested(gpu, "ArcFetch", twice, false));
    CHECK(!hm_cover_probe_requested(gpu, "backboardd", off, false));
    CHECK(!hm_cover_probe_requested(0x06030500, "ArcFetch", off, false));
}

// Compare actual packet-elision decisions on the matrix path with the
// existing path tests' pixel-centre raster. Include a near-full negative
// case. The packet model alone cannot tell whether a pixel was missed.
TEST(cover_quartz_rectangles_preserve_every_channel) {
    using namespace arcturus::engine;
    Gpu gpu(std::make_unique<FakeGpu>());
    std::string why;
    auto queue = CommandQueue::make(gpu, &why);
    auto data = newBuffer(gpu, 4096, &why);
    TextureDesc desc;
    desc.format = PixelFormat::kBGRA8Unorm;
    desc.usage = kTextureUsageRenderTarget;
    desc.width = kW;
    desc.height = kH;
    auto dst = Texture::make(gpu, desc, &why);
    CHECK(queue && data && dst);
    Matrix M;
    auto* in = static_cast<float*>(data->contents());
    std::memcpy(in, M.m, sizeof M.m);
    for (unsigned edge : {0u,1u}) {
        std::vector<Rect> rects = {{{0,0},{512,800},{}}, {{24,0},{700,1080},{}},
                                   {{121,160},{kW,kH},{}}, {{0,0},{float(kW-edge),kH},{}}};
        std::vector<uint32_t> pixels[2];
        const uint32_t colors[] = {0xff101233,0x9a880077,0x99120204,0x550101aa};
        for (unsigned enabled : {0u,1u}) {
            auto cb = queue->commandBuffer();
            cb->setCover(enabled);
            cb->setProfile(true);
            cb->enableSubmitCost(1);
            Program p{kernels::tri_flat_vs_air, kernels::tri_flat_fs_air, {}, "quad"};
            p.vs.cover = {CoverPosition::Matrix,0,2,0,0};
            p.fs.cover.rgba = 1;
            p.vertexDescriptor.attributes[0] = {VertexFormat::kFloat4,0,1};
            p.vertexDescriptor.layouts[1].stride = 16;
            RenderPass pass;
            pass.color0 = dst.get();
            Draw d;
            d.viewport = {0,0,kW,kH,0,1};
            d.vertexCount = 6;
            d.vertexBytes[1] = 96;
            d.vertexBytes[2] = 64;
            for (unsigned j = 0; j < rects.size(); ++j) {
                unsigned at = (j+1)*64;
                Bindings b;
                b.buffers = {{}, {data.get(),at*4}, {data.get(),0}};
                const auto& r = rects[j];
                for (unsigned i : {0u,1u,2u,1u,3u,2u}) {
                    in[at++] = (i&1 ? r.max : r.min)[0];
                    in[at++] = (i&2 ? r.max : r.min)[1];
                    in[at++] = 0.5f;
                    in[at++] = 1;
                }
                CHECK(cb->draw(p,pass,d,b,{}));
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            auto dead = cb->submitCost()->passes[0].dead;
            CHECK_EQ(dead, enabled && !edge && a6xx::kChipId == 0x06050002u ? 3u : 0u);
            auto& image = pixels[enabled];
            image.assign(kW*kH, dead ? 0xa5a5a5a5 : 0x88ff4500);
            for (unsigned j = dead; j < rects.size(); ++j) {
                auto pix = raster({rects[j]}, M);
                for (unsigned i = 0; i < pix.size(); ++i) if (pix[i]) image[i] = colors[j];
            }
        }
        CHECK(pixels[0] == pixels[1]);
    }
}
