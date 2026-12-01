// Board corners in a top camera picture (detect.h, detectBoardCorners)
//
// The board is one of the two Otsu classes (bright on a dark worktop or the other way round): the
// largest connected region of each class is tried. A board corner is the point of that region furthest
// in a machine diagonal (lower left = -X -Y ...), seen through the calibration matrix, as long as it
// isn't at the picture edge and the region fills about a quarter of a small disc around it (an outer
// corner; the worktop around a board corner fills three quarters). Then a straight line is fitted to
// each of the two edges near it, and the corner is where they cross.
//
// Only real board edges count: holes in the region (silkscreen, pads, reflections) are filled first, the
// edge lines are fitted robustly (stray points dropped), and both edges must be straight with a sharp
// brightness step across them. A soft light gradient on the worktop is neither, so it gives no corner.
//
// With a colour frame it first works on "board-ness" pictures, then the plain grey one:
//  1. colour distance from the worktop colour. Finds the top face of a green / blue / red board only: its dark
//     side face (thick board seen a little from the side) and its shadow are grey, like the paper in colour.
//  2. how much darker than the worktop right there (plus saturation), for black boards. The worktop brightness
//     is a smooth surface fitted to the bright parts of the picture (uneven light, shadow).
// White silkscreen and silver pads on the board are holes that get filled. The first picture that gives a
// corner passing all the checks wins.
#include "detect.h"

#include <algorithm>
#include <cmath>

namespace
{
    // Largest 4-connected region of pixels (> t) != dark; mask = 1 there. Returns its area.
    int largestRegion(const Gray &g, int t, bool dark, std::vector<uint8_t> &mask)
    {
        const int w = g.w, h = g.h, n = w * h;
        std::vector<int> label(n, 0);
        std::vector<int> stack;
        int best = 0, bestLabel = 0, next = 0;
        for (int i = 0; i < n; i++)
        {
            if (label[i] || ((g.px[i] > t) == dark))
                continue;
            ++next;
            int area = 0;
            stack.push_back(i);
            label[i] = next;
            while (!stack.empty())
            {
                const int p = stack.back();
                stack.pop_back();
                area++;
                const int x = p % w, y = p / w;
                const int nb[4] = {x > 0 ? p - 1 : -1, x < w - 1 ? p + 1 : -1, y > 0 ? p - w : -1, y < h - 1 ? p + w : -1};
                for (int q : nb)
                    if (q >= 0 && !label[q] && ((g.px[q] > t) != dark))
                    {
                        label[q] = next;
                        stack.push_back(q);
                    }
            }
            if (area > best)
                best = area, bestLabel = next;
        }
        mask.assign(n, 0);
        for (int i = 0; i < n; i++)
            mask[i] = label[i] == bestLabel && bestLabel;
        return best;
    }

    // Holes of the region (not reachable from the picture border outside it) become region
    void fillHoles(std::vector<uint8_t> &mask, int w, int h)
    {
        std::vector<uint8_t> out(mask.size(), 0);
        std::vector<int> stack;
        auto seed = [&](int i) {
            if (!mask[i] && !out[i])
                out[i] = 1, stack.push_back(i);
        };
        for (int x = 0; x < w; x++)
            seed(x), seed((h - 1) * w + x);
        for (int y = 0; y < h; y++)
            seed(y * w), seed(y * w + w - 1);
        while (!stack.empty())
        {
            const int p = stack.back();
            stack.pop_back();
            const int x = p % w, y = p / w;
            if (x > 0)
                seed(p - 1);
            if (x < w - 1)
                seed(p + 1);
            if (y > 0)
                seed(p - w);
            if (y < h - 1)
                seed(p + w);
        }
        for (size_t i = 0; i < mask.size(); i++)
            mask[i] = !out[i];
    }

    struct Line2
    {
        float px, py, dx, dy; // point, unit direction
        float rms = 0;        // distance of the points from it, px
        float t0 = 0, t1 = 0; // the points' extent along it
    };

    bool fitOnce(const std::vector<Pt> &p, Line2 &l)
    {
        if (p.size() < 8)
            return false;
        double mx = 0, my = 0;
        for (const Pt &q : p)
            mx += q.x, my += q.y;
        mx /= p.size(), my /= p.size();
        double sxx = 0, syy = 0, sxy = 0;
        for (const Pt &q : p)
            sxx += (q.x - mx) * (q.x - mx), syy += (q.y - my) * (q.y - my), sxy += (q.x - mx) * (q.y - my);
        const double a = 0.5 * atan2(2 * sxy, sxx - syy);
        l.px = (float)mx, l.py = (float)my, l.dx = (float)cos(a), l.dy = (float)sin(a);
        double e = 0;
        l.t0 = 1e30f, l.t1 = -1e30f;
        for (const Pt &q : p)
        {
            const float d = -(q.x - l.px) * l.dy + (q.y - l.py) * l.dx;
            const float t = (q.x - l.px) * l.dx + (q.y - l.py) * l.dy;
            e += d * d;
            l.t0 = std::min(l.t0, t), l.t1 = std::max(l.t1, t);
        }
        l.rms = (float)sqrt(e / p.size());
        return true;
    }

    // Fit, drop the points far off (pads at the edge, a scratch), fit again
    bool fitLine(std::vector<Pt> p, Line2 &l)
    {
        for (int pass = 0; pass < 3; pass++)
        {
            if (!fitOnce(p, l))
                return false;
            const float keep = std::max(1.5f, 2.0f * l.rms);
            std::vector<Pt> q;
            for (const Pt &a : p)
                if (fabsf(-(a.x - l.px) * l.dy + (a.y - l.py) * l.dx) <= keep)
                    q.push_back(a);
            if (q.size() == p.size())
                break;
            p.swap(q);
        }
        return fitOnce(p, l) && (l.t1 - l.t0) >= 8;
    }

    // The edge that leaves corner c: fitted near the corner first, then grown outwards along the line as
    // far as the points go on without a gap (stops where the edge ends: a notch, a tab, the next corner)
    bool growLine(const std::vector<Pt> &pts, Pt c, float r, Line2 &l)
    {
        std::vector<Pt> seed;
        for (const Pt &p : pts)
            if (hypotf(p.x - c.x, p.y - c.y) <= 3 * r)
                seed.push_back(p);
        if (!fitLine(seed, l))
            return false;
        size_t had = 0;
        for (int pass = 0; pass < 6; pass++) // the line gets better as it grows: look again
        {
            // points on the line, by their distance from the corner along it
            std::vector<std::pair<float, Pt>> on;
            for (const Pt &p : pts)
            {
                const float d = -(p.x - l.px) * l.dy + (p.y - l.py) * l.dx;
                if (fabsf(d) <= 2.5f)
                    on.push_back({fabsf((p.x - c.x) * l.dx + (p.y - c.y) * l.dy), p});
            }
            std::sort(on.begin(), on.end(), [](const std::pair<float, Pt> &a, const std::pair<float, Pt> &b) { return a.first < b.first; });
            const float gap = std::max(4.0f, r / 2);
            std::vector<Pt> keep;
            float last = on.empty() ? 0 : on[0].first;
            for (const auto &q : on)
            {
                if (q.first - last > gap)
                    break;
                keep.push_back(q.second);
                last = q.first;
            }
            if (!fitLine(keep, l))
                return false;
            if (keep.size() == had)
                break;
            had = keep.size();
        }
        return true;
    }

    // The shorter of two edges (less than 60 % of the other) gets the direction square to the longer one, in
    // machine millimetres (m: px -> mm), keeping its centre point
    void squareShort(const float m[4], Line2 &a, Line2 &b)
    {
        const float la = a.t1 - a.t0, lb = b.t1 - b.t0;
        if (la >= 0.6f * lb && lb >= 0.6f * la)
            return;
        Line2 &s = la < lb ? a : b;
        const Line2 &l = la < lb ? b : a;
        const float det = m[0] * m[3] - m[1] * m[2];
        if (fabsf(det) < 1e-12f)
            return;
        // long edge direction in mm, turned 90 degrees, back to px
        const float u = m[0] * l.dx + m[1] * l.dy, v = m[2] * l.dx + m[3] * l.dy;
        const float pu = -v, pv = u;
        float dx = (m[3] * pu - m[1] * pv) / det, dy = (-m[2] * pu + m[0] * pv) / det;
        const float n = hypotf(dx, dy);
        if (n < 1e-9f)
            return;
        dx /= n, dy /= n;
        if (dx * s.dx + dy * s.dy < 0)
            dx = -dx, dy = -dy;
        s.dx = dx, s.dy = dy;
    }

    // Brightness step across the line: mean a few px on one side minus the other, along the fitted part
    float stepAcross(const Gray &g, const Line2 &l, float d)
    {
        const float nx = -l.dy, ny = l.dx;
        double s = 0;
        int n = 0;
        for (int i = 0; i <= 16; i++)
        {
            const float t = l.t0 + (l.t1 - l.t0) * i / 16.0f;
            const float x = l.px + t * l.dx, y = l.py + t * l.dy;
            const int ax = (int)lroundf(x + nx * d), ay = (int)lroundf(y + ny * d);
            const int bx = (int)lroundf(x - nx * d), by = (int)lroundf(y - ny * d);
            if (ax < 0 || ay < 0 || bx < 0 || by < 0 || ax >= g.w || bx >= g.w || ay >= g.h || by >= g.h)
                continue;
            s += (int)g.px[ay * g.w + ax] - (int)g.px[by * g.w + bx];
            n++;
        }
        return n >= 6 ? (float)fabs(s / n) : 0.0f;
    }

    bool cross(const Line2 &a, const Line2 &b, float &x, float &y)
    {
        const float det = a.dx * (-b.dy) - a.dy * (-b.dx);
        if (fabsf(det) < 0.3f) // not far from parallel
            return false;
        const float rx = b.px - a.px, ry = b.py - a.py;
        const float t = (rx * (-b.dy) - ry * (-b.dx)) / det;
        x = a.px + t * a.dx, y = a.py + t * a.dy;
        return true;
    }

    // machine offset (mm, linear part of the calibration) of a pixel offset
    inline void toMm(const float m[4], float dx, float dy, float &u, float &v)
    {
        u = m[0] * dx + m[1] * dy;
        v = m[2] * dx + m[3] * dy;
    }

    const float DIRS[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}; // LL LR UR UL
    const float MIN_STEP = 25;  // grey levels across a board edge (board against worktop: usually 60 ... 150)

    // The corners of one region
    void cornersOf(const Gray &g, const std::vector<uint8_t> &mask, int w, int h, const float m[4], std::vector<BoardCornerPx> &out)
    {
        std::vector<Pt> edge; // region pixels next to a non-region pixel inside the picture
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                const int i = y * w + x;
                if (!mask[i])
                    continue;
                if ((x > 0 && !mask[i - 1]) || (x < w - 1 && !mask[i + 1]) || (y > 0 && !mask[i - w]) || (y < h - 1 && !mask[i + w]))
                    edge.push_back({(float)x, (float)y});
            }
        if (edge.empty())
            return;
        const float r = std::max(5.0f, std::min(w, h) / 40.0f); // quarter test, rounded corners
        const float margin = r + 2;
        const float reach = std::min(w, h) / 4.0f;
        for (int k = 0; k < 4; k++)
        {
            float best = -1e30f;
            Pt c{0, 0};
            for (const Pt &p : edge)
            {
                float u, v;
                toMm(m, p.x, p.y, u, v);
                const float f = DIRS[k][0] * u + DIRS[k][1] * v;
                if (f > best)
                    best = f, c = p;
            }
            if (c.x < margin || c.y < margin || c.x > w - 1 - margin || c.y > h - 1 - margin)
                continue; // the region goes on past the picture edge there
            int in = 0, all = 0;
            const int ri = (int)ceilf(r);
            for (int dy = -ri; dy <= ri; dy++)
                for (int dx = -ri; dx <= ri; dx++)
                    if (dx * dx + dy * dy <= r * r)
                    {
                        all++;
                        in += mask[((int)c.y + dy) * w + (int)c.x + dx];
                    }
            const float frac = (float)in / all;
            if (frac < 0.12f || frac > 0.42f)
                continue;
            // the two edges: along machine X and along machine Y, beyond the rounding of the corner
            std::vector<Pt> ex, ey;
            for (const Pt &p : edge)
            {
                const float d = hypotf(p.x - c.x, p.y - c.y);
                if (d < r * 1.5f || d > reach)
                    continue;
                if (p.x < 1 || p.y < 1 || p.x > w - 2 || p.y > h - 2)
                    continue;
                float u, v;
                toMm(m, p.x - c.x, p.y - c.y, u, v);
                // only the two edges that leave this corner (into the board's quarter, up to ~20 degrees turned)
                const float a = u * -DIRS[k][0], b = v * -DIRS[k][1];
                if (a < -0.35f * fabsf(b) || b < -0.35f * fabsf(a))
                    continue;
                (fabsf(u) > fabsf(v) ? ex : ey).push_back(p);
            }
            // both edges: straight lines, long enough, a sharp step across them, about square; else no corner
            Line2 lx, ly;
            float x, y;
            if (!growLine(ex, c, r, lx) || !growLine(ey, c, r, ly))
                continue;
            // A short edge (tab) has a poor angle: square to the long one (in machine mm), through its own points
            squareShort(m, lx, ly);
            if (!cross(lx, ly, x, y) || hypotf(x - c.x, y - c.y) > 3 * r)
                continue;
            const float minLen = std::max(8.0f, r); // a short tab edge is enough when the other edge is long
            if (lx.t1 - lx.t0 < minLen || ly.t1 - ly.t0 < minLen || lx.rms > 1.6f || ly.rms > 1.6f)
                continue;
            const float d = std::max(3.0f, r * 0.6f);
            if (stepAcross(g, lx, d) < MIN_STEP || stepAcross(g, ly, d) < MIN_STEP)
                continue;
            float ux, vx, uy, vy;
            toMm(m, lx.dx, lx.dy, ux, vx);
            toMm(m, ly.dx, ly.dy, uy, vy);
            const float cosA = (ux * uy + vx * vy) / std::max(1e-9f, hypotf(ux, vx) * hypotf(uy, vy));
            if (fabsf(cosA) > 0.35f)
                continue;
            out.push_back({k, x, y});
        }
    }
}

const char *boardCornerName(int kind)
{
    static const char *const N[4] = {"LL", "LR", "UR", "UL"};
    return kind >= 0 && kind < 4 ? N[kind] : "?";
}

namespace
{
    // Solve the n x n system A x = b (Gauss with pivoting); false if singular
    bool solve(int n, double *A, double *b, double *x)
    {
        for (int c = 0; c < n; c++)
        {
            int p = c;
            for (int r = c + 1; r < n; r++)
                if (fabs(A[r * n + c]) > fabs(A[p * n + c]))
                    p = r;
            if (fabs(A[p * n + c]) < 1e-12)
                return false;
            for (int k = 0; k < n; k++)
                std::swap(A[c * n + k], A[p * n + k]);
            std::swap(b[c], b[p]);
            for (int r = c + 1; r < n; r++)
            {
                const double f = A[r * n + c] / A[c * n + c];
                for (int k = c; k < n; k++)
                    A[r * n + k] -= f * A[c * n + k];
                b[r] -= f * b[c];
            }
        }
        for (int r = n - 1; r >= 0; r--)
        {
            double s = b[r];
            for (int k = r + 1; k < n; k++)
                s -= A[r * n + k] * x[k];
            x[r] = s / A[r * n + r];
        }
        return true;
    }

    // Worktop brightness as a smooth surface a0 + a1 x + a2 y + a3 x^2 + a4 xy + a5 y^2 (x, y in 0 ... 1):
    // a bright percentile of each cell, fitted again and again without the cells well below it (board)
    bool worktopSurface(const Gray &g, double a[6])
    {
        const int cs = std::max(8, g.w / 32);
        struct Cell
        {
            double x, y, v;
            bool use;
        };
        std::vector<Cell> cells;
        for (int cy = 0; cy + cs <= g.h; cy += cs)
            for (int cx = 0; cx + cs <= g.w; cx += cs)
            {
                int hist[256] = {0};
                for (int y = cy; y < cy + cs; y++)
                    for (int x = cx; x < cx + cs; x++)
                        hist[g.at(x, y)]++;
                int n = 0, v = 255;
                const int want = cs * cs / 10; // 90th percentile
                while (v > 0 && n + hist[v] < want)
                    n += hist[v--];
                cells.push_back({(cx + cs / 2.0) / g.w, (cy + cs / 2.0) / g.h, (double)v, true});
            }
        if (cells.size() < 12)
            return false;
        for (int pass = 0; pass < 6; pass++)
        {
            double A[36] = {0}, b[6] = {0};
            int used = 0;
            for (const Cell &c : cells)
            {
                if (!c.use)
                    continue;
                const double f[6] = {1, c.x, c.y, c.x * c.x, c.x * c.y, c.y * c.y};
                for (int i = 0; i < 6; i++)
                {
                    for (int j = 0; j < 6; j++)
                        A[i * 6 + j] += f[i] * f[j];
                    b[i] += f[i] * c.v;
                }
                used++;
            }
            if (used < 12 || !solve(6, A, b, a))
                return false;
            bool changed = false;
            for (Cell &c : cells)
            {
                const double s = a[0] + a[1] * c.x + a[2] * c.y + a[3] * c.x * c.x + a[4] * c.x * c.y + a[5] * c.y * c.y;
                const bool use = c.v >= 0.8 * s; // well below the worktop: board in this cell
                changed |= use != c.use;
                c.use = use;
            }
            if (!changed)
                break;
        }
        return true;
    }
}

std::vector<Gray> boardPictures(const Gray &luma, const std::vector<uint8_t> &yuyv)
{
    std::vector<Gray> out;
    if (yuyv.size() < (size_t)luma.w * luma.h * 2 || luma.w < 2)
        return out;
    double a[6];
    if (!worktopSurface(luma, a))
        return out;
    const int w = luma.w, h = luma.h;
    std::vector<float> surf((size_t)w * h);
    for (int y = 0; y < h; y++)
    {
        const double v = (y + 0.5) / h;
        for (int x = 0; x < w; x++)
        {
            const double u = (x + 0.5) / w;
            surf[(size_t)y * w + x] = (float)std::max(20.0, a[0] + a[1] * u + a[2] * v + a[3] * u * u + a[4] * u * v + a[5] * v * v);
        }
    }
    auto uv = [&](int x, int y, int &U, int &V) {
        const size_t i = ((size_t)y * w + (x & ~1)) * 2;
        U = yuyv[i + 1] - 128, V = yuyv[i + 3] - 128;
    };
    // worktop colour: median U / V where it is as bright as the worktop
    int hu[256] = {0}, hv[256] = {0}, n = 0;
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2)
            if (luma.at(x, y) >= 0.85f * surf[(size_t)y * w + x])
            {
                int U, V;
                uv(x, y, U, V);
                hu[U + 128]++, hv[V + 128]++, n++;
            }
    if (n > 100)
    {
        int pu = 0, pv = 0;
        for (int s = 0, i = 0; i < 256; i++)
            if ((s += hu[i]) >= n / 2)
            {
                pu = i - 128;
                break;
            }
        for (int s = 0, i = 0; i < 256; i++)
            if ((s += hv[i]) >= n / 2)
            {
                pv = i - 128;
                break;
            }
        Gray c(w, h);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                int U, V;
                uv(x, y, U, V);
                c.at(x, y) = (uint8_t)std::min(255.0f, 8.0f * hypotf((float)(U - pu), (float)(V - pv)));
            }
        out.push_back(std::move(c));
    }
    Gray f(w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            int U, V;
            uv(x, y, U, V);
            const float dark = std::max(0.0f, 1.0f - luma.at(x, y) / surf[(size_t)y * w + x]); // 0 = as bright as the worktop
            f.at(x, y) = (uint8_t)std::min(255.0f, 255.0f * dark + 2.5f * hypotf((float)U, (float)V));
        }
    out.push_back(std::move(f));
    return out;
}

bool detectBoardCorners(const Gray &luma, const float m[4], std::vector<BoardCornerPx> &out, std::string &err,
                        const std::vector<uint8_t> *yuyv)
{
    out.clear();
    if (luma.empty())
        return err = "no picture", false;
    if (yuyv)
        for (const Gray &b : boardPictures(luma, *yuyv))
        {
            if (detectBoardCorners(b, m, out, err, nullptr))
                return true;
            out.clear();
        }
    const Gray &g0 = luma;
    const int f = g0.w > 900 ? 2 : 1;
    Gray g = boxBlur3(boxBlur3(scaleDown(g0, f)));
    const int t = otsu(g);
    // enough contrast between the two classes?
    double s[2] = {0, 0};
    int n[2] = {0, 0};
    for (uint8_t v : g.px)
        s[v > t] += v, n[v > t]++;
    if (!n[0] || !n[1] || s[1] / n[1] - s[0] / n[0] < 20)
        return err = "no board edge in the picture (too little contrast)", false;
    // pixel matrix of the scaled picture: one of its pixels is f of the original
    const float ms[4] = {m[0] * f, m[1] * f, m[2] * f, m[3] * f};
    std::vector<BoardCornerPx> best;
    int bestArea = 0;
    for (int dark = 0; dark < 2; dark++)
    {
        std::vector<uint8_t> mask;
        const int area = largestRegion(g, t, dark != 0, mask);
        if (area < g.w * g.h / 50)
            continue;
        fillHoles(mask, g.w, g.h);
        std::vector<BoardCornerPx> c;
        cornersOf(g, mask, g.w, g.h, ms, c);
        if (c.size() > best.size() || (c.size() == best.size() && !c.empty() && area < bestArea))
            best = c, bestArea = area;
    }
    if (best.empty())
        return err = "no board corner in the picture (needs both edges straight and sharp)", false;
    for (BoardCornerPx &c : best)
    {
        c.x = (c.x + 0.5f) * f - 0.5f;
        c.y = (c.y + 0.5f) * f - 0.5f;
    }
    out = best;
    return true;
}
