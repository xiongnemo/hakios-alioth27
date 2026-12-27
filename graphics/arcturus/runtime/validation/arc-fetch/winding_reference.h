// SPDX-License-Identifier: MIT
// A star with a hole, filled by a fan from one centre: every segment one triangle, +1 where it faces front and -1 where
// it faces back, so that what the fan covers outside the shape cancels.
#ifndef WINDING_REFERENCE_H
#define WINDING_REFERENCE_H
#include <math.h>
#include <stdbool.h>

enum { WindingSide = 256, WindingPoints = 16, WindingSegments = 2 * WindingPoints, WindingPerInstance = 21 };

struct winding_segment { float ax, ay, bx, by; };

// (coordinates in sixteenths of a pixel, which the rasteriser holds exactly)
static float windingSnap(double v) { return (float)(floor(v * 16.0) / 16.0); }

static const float windingCentre[2] = {121.1875f, 131.4375f};

// the outer contour clockwise as the screen shows it, the hole the other way round; REVERSE turns both about
static void windingShape(struct winding_segment *out, bool reverse)
{
    unsigned n = 0;
    for (unsigned ring = 0; ring < 2; ++ring) {
        for (unsigned i = 0; i < WindingPoints; ++i) {
            float p[2][2];
            for (unsigned e = 0; e < 2; ++e) {
                const unsigned at = (i + e) % WindingPoints;
                const double r = ring ? (at & 1 ? 22.0 : 34.0) : (at & 1 ? 58.0 : 112.0);
                const double turn = 2.0 * 3.14159265358979 * (at + 0.23) / WindingPoints * (ring ? -1.0 : 1.0);
                p[e][0] = windingSnap(127.3 + r * cos(turn));
                p[e][1] = windingSnap(128.7 + r * sin(turn));
            }
            const unsigned a = reverse ? 1 : 0;
            out[n++] = (struct winding_segment){p[a][0], p[a][1], p[1 - a][0], p[1 - a][1]};
        }
    }
}

struct winding_result { int fronts, winding; bool close; };

static double windingEdge(double ax, double ay, double bx, double by, double x, double y)
{
    return (bx - ax) * (y - ay) - (by - ay) * (x - ax);
}

// CLOCKWISE: the pass's front face is the clockwise one, as the screen shows it (y down)
static struct winding_result windingExpected(const struct winding_segment *s, unsigned count, unsigned px, unsigned py, bool clockwise)
{
    struct winding_result r = {0, 0, false};
    const double x = px + 0.5, y = py + 0.5, cx = windingCentre[0], cy = windingCentre[1];
    for (unsigned i = 0; i < count; ++i) {
        const double area = windingEdge(cx, cy, s[i].ax, s[i].ay, s[i].bx, s[i].by);
        const double e[3] = {windingEdge(cx, cy, s[i].ax, s[i].ay, x, y), windingEdge(s[i].ax, s[i].ay, s[i].bx, s[i].by, x, y),
                             windingEdge(s[i].bx, s[i].by, cx, cy, x, y)};
        const double l[3] = {hypot(s[i].ax - cx, s[i].ay - cy), hypot(s[i].bx - s[i].ax, s[i].by - s[i].ay),
                             hypot(cx - s[i].bx, cy - s[i].by)};
        const double sign = area > 0 ? 1.0 : -1.0;
        bool in = area != 0, near = area != 0, on = false;
        for (unsigned k = 0; k < 3; ++k) {
            const double d = l[k] > 0 ? sign * e[k] / l[k] : 0;
            in = in && d > 0;
            near = near && d > -0.02;
            on = on || fabs(d) <= 0.02;
        }
        r.close = r.close || (near && on);
        if (!in) continue;
        const bool front = (area > 0) == clockwise;
        r.fronts += front;
        r.winding += front ? 1 : -1;
    }
    return r;
}
#endif
