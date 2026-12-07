// mf_sax_ai.h - Pure-logic tactical & sector navigation AI for Roaming SA-X.
//
// Used exclusively by mf_sax.cpp when Roaming SA-X mode is enabled. Kept free
// of guest-bus dependencies so every navigation, vision, and pathfinding rule
// is directly unit-tested by mf_sax_tests.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace mf_sax_ai {

constexpr uint8_t kClipAir = 0;
constexpr uint8_t kClipSolid = 1;
constexpr uint8_t kClipLastSlope = 7;
constexpr uint8_t kClipPlatform = 12;

constexpr uint8_t kDiagNone = 0;
constexpr uint8_t kDiagUp = 1;
constexpr uint8_t kDiagDown = 2;

constexpr int kSubPixelsPerBlock = 64;

struct MapRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

// --- Sector-map BFS pathfinding & predictive interception --------------------
// Finds the next minimap step for the wandering hunter across a 32x32 sector
// map, navigating around dead ends and U-bends instead of getting stuck in
// greedy Manhattan local minima. When Samus has a non-zero travel heading
// (samus_dx, samus_dy), prefers intercepting 1-2 screens ahead of her.
template <typename IsRoomTile>
bool choose_sector_step(int cur_x, int cur_y, int prev_x, int prev_y,
                        int samus_x, int samus_y, int samus_dx, int samus_dy,
                        const MapRect& samus_room, int bias_pct, uint32_t rng,
                        IsRoomTile&& is_room, int* out_x, int* out_y) {
    constexpr int kDim = 32;
    constexpr int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    if (cur_x < 0 || cur_x >= kDim || cur_y < 0 || cur_y >= kDim) return false;

    auto walkable = [&](int x, int y) {
        return x >= 0 && x < kDim && y >= 0 && y < kDim &&
               is_room(x, y) && !samus_room.contains(x, y);
    };

    // Collect valid immediate neighbors (preferring non-backtracking moves).
    int opts[4], opt_n = 0;
    int fwd_opts[4], fwd_n = 0;
    const int tie = static_cast<int>(rng & 3u);
    for (int i = 0; i < 4; ++i) {
        const int d = (i + tie) & 3;
        const int nx = cur_x + kDirs[d][0];
        const int ny = cur_y + kDirs[d][1];
        if (!walkable(nx, ny)) continue;
        opts[opt_n++] = d;
        if (nx != prev_x || ny != prev_y) fwd_opts[fwd_n++] = d;
    }
    if (opt_n == 0) return false;

    // Pick a goal tile outside Samus's current room: first try 1-2 tiles ahead
    // along Samus's travel heading (predictive ambush/interception), otherwise
    // any walkable tile adjacent to Samus's room (closest to Samus's tile).
    std::array<int16_t, kDim * kDim> dist{};
    dist.fill(-1);
    std::array<uint16_t, kDim * kDim> queue{};
    int qh = 0, qt = 0;

    auto seed_goal = [&](int gx, int gy) {
        if (!walkable(gx, gy)) return false;
        const int idx = gy * kDim + gx;
        if (dist[idx] >= 0) return true;
        dist[idx] = 0;
        queue[qt++] = static_cast<uint16_t>(idx);
        return true;
    };

    bool seeded = false;
    if (samus_dx != 0 || samus_dy != 0) {
        // Walk forward from Samus's tile along her travel vector until we leave
        // her current room (1..3 screens ahead) to cut off her exit route.
        for (int step = 1; step <= 4; ++step) {
            const int ix = samus_x + samus_dx * step;
            const int iy = samus_y + samus_dy * step;
            if (samus_room.contains(ix, iy)) continue;
            if (seed_goal(ix, iy)) {
                seeded = true;
                // Also seed one screen past the exit if available.
                seed_goal(ix + samus_dx, iy + samus_dy);
            }
            break;
        }
    }

    // Seed tiles bordering Samus's current room (so BFS always has a connected
    // target even if Samus is stationary or heading into a dead end).
    if (!seeded) {
        int best_border_d = 1 << 20;
        for (int y = 0; y < kDim; ++y) {
            for (int x = 0; x < kDim; ++x) {
                if (!walkable(x, y)) continue;
                bool touches_room = false;
                for (int d = 0; d < 4; ++d) {
                    if (samus_room.contains(x + kDirs[d][0], y + kDirs[d][1])) {
                        touches_room = true;
                        break;
                    }
                }
                if (!touches_room) continue;
                const int md = std::abs(x - samus_x) + std::abs(y - samus_y);
                if (md < best_border_d) best_border_d = md;
            }
        }
        for (int y = 0; y < kDim; ++y) {
            for (int x = 0; x < kDim; ++x) {
                if (!walkable(x, y)) continue;
                bool touches_room = false;
                for (int d = 0; d < 4; ++d) {
                    if (samus_room.contains(x + kDirs[d][0], y + kDirs[d][1])) {
                        touches_room = true;
                        break;
                    }
                }
                if (!touches_room) continue;
                const int md = std::abs(x - samus_x) + std::abs(y - samus_y);
                if (md <= best_border_d + 1) {
                    seed_goal(x, y);
                    seeded = true;
                }
            }
        }
    }

    // Run reverse BFS from seeded goal tiles to find true shortest-path distance.
    while (qh < qt) {
        const int idx = queue[qh++];
        const int x = idx % kDim, y = idx / kDim;
        const int16_t next_d = static_cast<int16_t>(dist[idx] + 1);
        for (int d = 0; d < 4; ++d) {
            const int nx = x + kDirs[d][0], ny = y + kDirs[d][1];
            if (!walkable(nx, ny)) continue;
            const int nidx = ny * kDim + nx;
            if (dist[nidx] >= 0) continue;
            dist[nidx] = next_d;
            queue[qt++] = static_cast<uint16_t>(nidx);
        }
    }

    // Choose best neighbor by BFS distance (fallback to Manhattan if disconnected).
    int best_dir = opts[0];
    int best_score = 1 << 20;
    const int cur_dist = dist[cur_y * kDim + cur_x];
    for (int i = 0; i < opt_n; ++i) {
        const int d = opts[i];
        const int nx = cur_x + kDirs[d][0], ny = cur_y + kDirs[d][1];
        const int nd = dist[ny * kDim + nx];
        int score = (nd >= 0)
            ? (nd * 16 + std::abs(nx - samus_x) + std::abs(ny - samus_y))
            : (10000 + (std::abs(nx - samus_x) + std::abs(ny - samus_y)) * 16);
        // Slightly discourage immediately stepping back to prev_x, prev_y on ties.
        if (nx == prev_x && ny == prev_y && opt_n > 1) score += 4;
        if (score < best_score) {
            best_score = score;
            best_dir = d;
        }
    }

    // If already standing right on an intercept/border tile (cur_dist == 0), hold
    // position when biased so it can ambush Samus instead of wandering away.
    const bool use_best = (static_cast<int>((rng >> 8) % 100u) < bias_pct);
    if (use_best && cur_dist == 0 && seeded) {
        *out_x = cur_x;
        *out_y = cur_y;
        return true;
    }

    int chosen = best_dir;
    if (!use_best) {
        if (fwd_n > 0) {
            chosen = fwd_opts[(rng >> 16) % static_cast<uint32_t>(fwd_n)];
        } else {
            chosen = opts[(rng >> 16) % static_cast<uint32_t>(opt_n)];
        }
    }
    *out_x = cur_x + kDirs[chosen][0];
    *out_y = cur_y + kDirs[chosen][1];
    return true;
}

// --- True 2D Line-of-Sight & Tactical Aiming ---------------------------------
struct VisionResult {
    bool visible = false;    // unobstructed visual LOS (or close proximity)
    bool can_shoot = false;  // clear firing lane along chosen beam angle
    uint8_t aim = kDiagNone;
    bool samus_on_right = false;
    bool samus_below = false;
    bool far_x = false;      // |dx| > 10 blocks
};

template <typename IsSolidBlock>
bool ray_clear(int x0, int y0, int x1, int y1, IsSolidBlock&& is_solid) {
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    const int steps = std::max(std::abs(dx), std::abs(dy)) / 16;  // quarter-block steps
    if (steps <= 1) return true;
    for (int i = 1; i < steps; ++i) {
        const int px = x0 + (dx * i) / steps;
        const int py = y0 + (dy * i) / steps;
        const int bx = px / kSubPixelsPerBlock;
        const int by = py / kSubPixelsPerBlock;
        if (is_solid(bx, by)) return false;
    }
    return true;
}

template <typename IsSolidBlock>
VisionResult evaluate_vision(int sax_x, int sax_y, bool facing_right, bool already_alert,
                             int samus_x, int samus_y, bool samus_morphed,
                             IsSolidBlock&& is_solid) {
    VisionResult r{};
    const int dx = samus_x - sax_x;
    const int dy = (samus_y + 4) - sax_y;  // match SaXSeeAndLocateSamus PIXEL_SIZE offset
    r.samus_on_right = dx > 0;
    r.samus_below = dy > 0;
    const int adx = std::abs(dx);
    const int ady = std::abs(dy);
    r.far_x = adx > kSubPixelsPerBlock * 10;

    const int max_blocks = already_alert ? 11 : 10;
    const int max_dist = max_blocks * kSubPixelsPerBlock;
    if (adx > max_dist || ady > max_dist) return r;

    // Eye & target heights (sub-pixels; y grows downward).
    const int eye_y = sax_y - (kSubPixelsPerBlock + kSubPixelsPerBlock / 2);
    const int target_y = samus_y - (samus_morphed ? (kSubPixelsPerBlock / 2) : kSubPixelsPerBlock);
    const bool in_front = (facing_right && dx >= -16) || (!facing_right && dx <= 16);
    const bool close_proximity = (adx <= kSubPixelsPerBlock * 2 + 32) &&
                                 (ady <= kSubPixelsPerBlock * 2 + 32);

    // Unalerted SA-X sees in a wide forward cone (+-65 deg) or senses Samus at
    // very close range (<= 2.5 blocks) behind it; alerted SA-X has full 360 LOS.
    const bool in_cone = already_alert || close_proximity ||
                         (in_front && ady <= adx * 2 + kSubPixelsPerBlock);
    if (!in_cone) return r;

    const bool los = ray_clear(sax_x, eye_y, samus_x, target_y, is_solid);
    if (!los) return r;
    r.visible = true;

    // Pick best beam angle (horizontal vs 45-deg up/down) and check whether
    // Samus lies inside that beam's firing corridor and muzzle is unobstructed.
    const int tdy = target_y - eye_y;
    const int atdy = std::abs(tdy);
    int muzzle_x = sax_x + (r.samus_on_right ? (kSubPixelsPerBlock + 4) : -(kSubPixelsPerBlock + 4));
    int muzzle_y = sax_y - (kSubPixelsPerBlock + 16);

    if (atdy * 2 <= adx + 32) {
        r.aim = kDiagNone;
        muzzle_y = sax_y - (kSubPixelsPerBlock + 16);
        r.can_shoot = (adx <= kSubPixelsPerBlock * 9) &&
                      (atdy <= kSubPixelsPerBlock + 24);
    } else if (tdy < 0) {
        r.aim = kDiagUp;
        muzzle_y = sax_y - (kSubPixelsPerBlock * 2 + 8);
        r.can_shoot = (adx >= 32 && adx <= kSubPixelsPerBlock * 8) &&
                      (std::abs(atdy - adx) <= kSubPixelsPerBlock * 2 - 16);
    } else {
        r.aim = kDiagDown;
        muzzle_y = sax_y - (kSubPixelsPerBlock - 16);
        r.can_shoot = (adx >= 32 && adx <= kSubPixelsPerBlock * 8) &&
                      (std::abs(atdy - adx) <= kSubPixelsPerBlock * 2 - 16);
    }

    if (r.can_shoot) {
        if (is_solid(muzzle_x / kSubPixelsPerBlock, muzzle_y / kSubPixelsPerBlock) ||
            !ray_clear(muzzle_x, muzzle_y, samus_x, target_y, is_solid)) {
            r.can_shoot = false;
        }
    }
    return r;
}

// --- In-Room 2D Platforming & Navigation Brain -------------------------------
enum class NavAction : uint8_t {
    kContinue = 0,
    kTurnAround,
    kJump,
    kDropDown,
    kMorph,
};

struct NavDecision {
    NavAction action = NavAction::kContinue;
    uint8_t jump_arc = 1;  // 1..4 matching sSaXJumpYVelocity_1..4
    bool reachable = false;
    int path_dist = -1;
};

// Choose the exact sSaXJumpYVelocity index (1=1.6b, 2=3.2b, 3=6.7b, 4=0.7b low)
// needed to clear a rise of `rise_blocks` while respecting ceiling clearance.
inline uint8_t select_jump_arc(int rise_blocks, int headroom_blocks) {
    if (rise_blocks <= 0) return headroom_blocks <= 2 ? 4u : 1u;
    if (rise_blocks == 1) return 1u;
    if (rise_blocks <= 3) return headroom_blocks >= 3 ? 2u : 1u;
    return headroom_blocks >= 5 ? 3u : 2u;
}

// Compute a local 2D platforming BFS from (target_bx, target_by) over a window
// up to 48x32 blocks and decide the best immediate action for a running SA-X.
template <typename Grid>
NavDecision plan_room_navigation(const Grid& g, int sax_x, int sax_y,
                                 bool facing_right, int target_x, int target_y) {
    NavDecision out{};
    const int sax_bx = std::clamp(sax_x / kSubPixelsPerBlock, 0, g.w - 1);
    // Feet sit on top of block `sax_y / 64`, so the lower body block is `(sax_y - 1) / 64`.
    const int sax_by = std::clamp((sax_y - 1) / kSubPixelsPerBlock, 0, g.h - 1);
    const int tgt_bx = std::clamp(target_x / kSubPixelsPerBlock, 0, g.w - 1);
    const int tgt_by = std::clamp((target_y - 1) / kSubPixelsPerBlock, 0, g.h - 1);

    // Local BFS window covering both SA-X and target with padding.
    constexpr int kMaxW = 48, kMaxH = 32;
    const int min_x = std::clamp(std::min(sax_bx, tgt_bx) - 10, 0, std::max(0, g.w - 1));
    const int max_x = std::clamp(std::max(sax_bx, tgt_bx) + 10, 0, std::max(0, g.w - 1));
    const int min_y = std::clamp(std::min(sax_by, tgt_by) - 8, 0, std::max(0, g.h - 1));
    const int max_y = std::clamp(std::max(sax_by, tgt_by) + 8, 0, std::max(0, g.h - 1));
    const int ox = std::clamp(min_x, 0, std::max(0, g.w - 1));
    const int oy = std::clamp(min_y, 0, std::max(0, g.h - 1));
    const int ww = std::min(kMaxW, std::min(g.w - ox, max_x - ox + 1));
    const int wh = std::min(kMaxH, std::min(g.h - oy, max_y - oy + 1));
    if (ww <= 0 || wh <= 0) return out;

    auto in_win = [&](int x, int y) {
        return x >= ox && x < ox + ww && y >= oy && y < oy + wh;
    };
    auto standable = [&](int x, int y) {
        return g.air(x, y) && g.air(x, y - 1) && g.floor(x, y + 1);
    };
    auto morphable = [&](int x, int y) {
        return g.air(x, y) && !g.air(x, y - 1) && g.floor(x, y + 1);
    };
    auto walkable_cell = [&](int x, int y) {
        return g.air(x, y) && g.floor(x, y + 1);
    };

    // Snap target down to nearest floor cell if Samus is mid-air.
    int goal_x = tgt_bx, goal_y = tgt_by;
    for (int d = 0; d <= 6 && goal_y + d < g.h - 1; ++d) {
        if (walkable_cell(goal_x, goal_y + d)) {
            goal_y += d;
            break;
        }
    }

    // Reverse BFS over walkable cells (standable or morphable) + jump/drop edges.
    static constexpr int kCap = kMaxW * kMaxH;
    std::array<int16_t, kCap> dist{};
    dist.fill(-1);
    std::array<uint16_t, kCap> queue{};
    int qh = 0, qt = 0;

    auto push = [&](int x, int y, int16_t d) {
        if (!in_win(x, y)) return;
        const int idx = (y - oy) * ww + (x - ox);
        if (dist[idx] >= 0 && dist[idx] <= d) return;
        dist[idx] = d;
        if (qt < kCap) queue[qt++] = static_cast<uint16_t>(idx);
    };

    if (in_win(goal_x, goal_y) && g.air(goal_x, goal_y)) {
        push(goal_x, goal_y, 0);
    }

    while (qh < qt) {
        const int idx = queue[qh++];
        const int x = ox + (idx % ww);
        const int y = oy + (idx / ww);
        const int16_t cur_d = dist[idx];
        const int16_t nd = static_cast<int16_t>(cur_d + 1);

        // 1) Horizontal step on same floor or 1-block slope step up/down.
        for (int sdx : {-1, 1}) {
            const int nx = x + sdx;
            if (!in_win(nx, y)) continue;
            for (int sdy : {0, -1, 1}) {
                const int ny = y + sdy;
                if (!in_win(nx, ny)) continue;
                if (walkable_cell(nx, ny)) push(nx, ny, nd);
            }
        }

        // 2) Reverse of jumping UP: a standable cell below (ny = y + 1..6) within
        //    horizontal reach (nx = x +- 1..3) that can jump up to (x, y).
        if (standable(x, y)) {
            for (int rise = 1; rise <= 6; ++rise) {
                const int ny = y + rise;
                if (!in_win(x, ny)) break;
                for (int sdx : {-3, -2, -1, 1, 2, 3}) {
                    const int nx = x + sdx;
                    if (!in_win(nx, ny) || !standable(nx, ny)) continue;
                    // Verify vertical shaft clearance above launch cell (nx, ny)
                    // up to landing height y.
                    bool clear = true;
                    for (int cy = ny - 1; cy >= y - 1; --cy) {
                        if (!g.air(nx, cy)) { clear = false; break; }
                    }
                    if (clear) push(nx, ny, static_cast<int16_t>(cur_d + 2));
                }
            }
        }

        // 3) Reverse of dropping DOWN: a standable cell higher up (ny = y - 1..8)
        //    adjacent to an open shaft leading straight down to (x, y).
        if (walkable_cell(x, y)) {
            bool shaft_clear = true;
            for (int drop = 1; drop <= 8 && shaft_clear; ++drop) {
                const int ny = y - drop;
                if (ny < oy || !g.air(x, ny)) { shaft_clear = false; break; }
                for (int sdx : {-1, 1}) {
                    const int nx = x + sdx;
                    if (in_win(nx, ny) && standable(nx, ny)) {
                        push(nx, ny, static_cast<int16_t>(cur_d + 2));
                    }
                }
            }
        }

        // 4) Reverse of jumping ACROSS a 1..3 block pit at the same height.
        if (standable(x, y)) {
            for (int gap = 2; gap <= 4; ++gap) {
                for (int sdx : {-1, 1}) {
                    const int nx = x + sdx * gap;
                    if (!in_win(nx, y) || !standable(nx, y)) continue;
                    bool gap_air = true;
                    for (int k = 1; k < gap; ++k) {
                        if (!g.air(x + sdx * k, y) || !g.air(x + sdx * k, y - 1)) {
                            gap_air = false;
                            break;
                        }
                    }
                    if (gap_air) push(nx, y, static_cast<int16_t>(cur_d + 2));
                }
            }
        }
    }

    auto dist_at = [&](int x, int y) -> int {
        if (!in_win(x, y)) return -1;
        return dist[(y - oy) * ww + (x - ox)];
    };

    const int cur_d = dist_at(sax_bx, sax_by);
    out.reachable = cur_d >= 0;
    out.path_dist = cur_d;

    const int dir = facing_right ? 1 : -1;
    const int sub_x = sax_x & 63;
    // Measure headroom directly above SA-X.
    int headroom = 0;
    for (int h = 1; h <= 7; ++h) {
        if (g.air(sax_bx, sax_by - h)) ++headroom;
        else break;
    }

    // Helper: best reachable distance on the `side` (+1 right, -1 left) from SA-X.
    auto side_best = [&](int s) -> int {
        int best = 1 << 20;
        for (int dx = 1; dx <= 3; ++dx) {
            for (int dy = -6; dy <= 6; ++dy) {
                const int d = dist_at(sax_bx + s * dx, sax_by + dy);
                if (d >= 0 && d < best) best = d;
            }
        }
        return best;
    };

    const int fwd_best = side_best(dir);
    const int back_best = side_best(-dir);

    // 1) Turn around immediately if the target / BFS path is behind us!
    //    (Fixes vanilla SA-X running 10 blocks the wrong way when Samus jumps over it.)
    const int raw_dx = target_x - sax_x;
    const bool target_behind = (facing_right && raw_dx < -40) || (!facing_right && raw_dx > 40);
    if (out.reachable) {
        if (back_best < fwd_best && (cur_d < 0 || back_best < cur_d)) {
            out.action = NavAction::kTurnAround;
            return out;
        }
    } else if (target_behind) {
        out.action = NavAction::kTurnAround;
        return out;
    }

    // 2) Check for a 1-block Morph Ball tunnel directly ahead at floor level.
    const int ahead1 = sax_bx + dir;
    const int ahead2 = sax_bx + dir * 2;
    const bool near_front_edge = facing_right ? (sub_x >= 20) : (sub_x <= 44);
    if (near_front_edge && morphable(ahead1, sax_by)) {
        const int md1 = dist_at(ahead1, sax_by);
        const int md2 = dist_at(ahead2, sax_by);
        const bool tunnel_helps = (md1 >= 0 && (cur_d < 0 || md1 < cur_d)) ||
                                  (md2 >= 0 && (cur_d < 0 || md2 < cur_d)) ||
                                  (!out.reachable && std::abs(target_y - sax_y) <= kSubPixelsPerBlock * 2 &&
                                   ((facing_right && raw_dx > 0) || (!facing_right && raw_dx < 0)));
        if (tunnel_helps) {
            out.action = NavAction::kMorph;
            return out;
        }
    }

    // 3) Check for a wall obstacle ahead (1..6 blocks high): climb with the exact
    //    jump arc, or turn around if it's an impassable wall.
    const bool wall_ahead = !g.air(ahead1, sax_by) || !g.air(ahead1, sax_by - 1);
    const bool wall_near = wall_ahead && (facing_right ? (sub_x >= 12) : (sub_x <= 52));
    if (wall_near) {
        // Measure wall height above current floor.
        int wall_h = 0;
        for (int r = 1; r <= 7; ++r) {
            if (g.air(ahead1, sax_by - r) && g.air(ahead1, sax_by - r - 1)) {
                wall_h = r;
                break;
            }
        }
        // Check ceiling clearance above launch position.
        if (wall_h >= 1 && wall_h <= 6 && headroom >= wall_h) {
            out.action = NavAction::kJump;
            out.jump_arc = select_jump_arc(wall_h, headroom);
            return out;
        }
        // Impassable wall ahead: turn around rather than headbutting it.
        out.action = NavAction::kTurnAround;
        return out;
    }

    // 4) Check for a pit / drop-off ahead (air below ahead1):
    //    If Samus or BFS goes DOWN into the pit, DROP DOWN instead of jumping over it!
    if (near_front_edge && g.air(ahead1, sax_by) && !g.floor(ahead1, sax_by + 1)) {
        bool drop_leads_closer = false;
        for (int drop = 1; drop <= 8; ++drop) {
            if (!g.air(ahead1, sax_by + drop)) break;
            if (g.floor(ahead1, sax_by + drop + 1)) {
                const int dd = dist_at(ahead1, sax_by + drop);
                if (dd >= 0 && (cur_d < 0 || dd < cur_d)) drop_leads_closer = true;
                break;
            }
        }
        if (!drop_leads_closer && !out.reachable && target_y > sax_y + kSubPixelsPerBlock) {
            drop_leads_closer = true;
        }
        if (drop_leads_closer) {
            out.action = NavAction::kDropDown;
            return out;
        }
        // Otherwise jump cleanly across the gap!
        out.action = NavAction::kJump;
        out.jump_arc = select_jump_arc(0, headroom);
        return out;
    }

    // 5) Proactive upward platforming on flat ground!
    //    If BFS (or Samus directly above) leads onto an elevated ledge 1..6 blocks
    //    up ahead within 1..3 blocks horizontally, jump up onto it!
    const bool want_higher = (target_y < sax_y - kSubPixelsPerBlock) ||
                             (out.reachable && cur_d > 0);
    if (want_higher && headroom >= 2) {
        int best_rise = 0;
        int best_ledge_d = (cur_d >= 0) ? cur_d : (1 << 20);
        for (int dx = 1; dx <= 3; ++dx) {
            const int lx = sax_bx + dir * dx;
            for (int rise = 1; rise <= std::min(6, headroom); ++rise) {
                const int ly = sax_by - rise;
                if (!in_win(lx, ly) || !standable(lx, ly)) continue;
                const int ld = dist_at(lx, ly);
                if (ld >= 0 && ld < best_ledge_d) {
                    // Confirm horizontal jump path isn't blocked by a ceiling/wall.
                    bool path_ok = true;
                    for (int cy = sax_by - 1; cy >= ly - 1; --cy) {
                        if (!g.air(sax_bx, cy)) { path_ok = false; break; }
                    }
                    if (!path_ok) continue;
                    best_ledge_d = ld;
                    best_rise = rise;
                }
            }
        }
        if (best_rise > 0) {
            out.action = NavAction::kJump;
            out.jump_arc = select_jump_arc(best_rise, headroom);
            return out;
        }
    }

    out.action = NavAction::kContinue;
    return out;
}

// --- Reachability-Aware Room Spawn Selection ---------------------------------
// Scores floor spots reachable from Samus in ClipMap so the wandering SA-X
// never spawns trapped in an unreachable sealed room pocket.
template <typename Grid>
bool choose_reachable_spawn(const Grid& g, int samus_bx, int samus_by,
                            int min_spawn_blocks, uint32_t rng_seed,
                            int* out_bx, int* out_by) {
    if (g.w < 8 || g.h < 6 || g.w * g.h > 0x3000) return false;
    const int n = g.w * g.h;
    std::array<uint8_t, 0x3000> visited{};
    std::array<uint16_t, 0x3000> queue{};
    int qh = 0, qt = 0;

    const int sx = std::clamp(samus_bx, 1, g.w - 2);
    const int sy = std::clamp(samus_by, 1, g.h - 2);
    auto push = [&](int x, int y) {
        if (x < 1 || x >= g.w - 1 || y < 1 || y >= g.h - 1) return;
        const int idx = y * g.w + x;
        if (visited[idx] || !g.air(x, y)) return;
        visited[idx] = 1;
        if (qt < n) queue[qt++] = static_cast<uint16_t>(idx);
    };

    push(sx, sy);
    if (qt == 0) push(sx, sy - 1);
    while (qh < qt) {
        const int idx = queue[qh++];
        const int x = idx % g.w, y = idx / g.w;
        push(x + 1, y);
        push(x - 1, y);
        push(x, y + 1);
        push(x, y - 1);
    }

    uint32_t rng = rng_seed ? rng_seed : 0x9E3779B9u;
    auto next_rng = [&]() {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        return rng;
    };

    int best_score = -1000000;
    int best_x = -1, best_y = -1;
    for (int x = 2; x < g.w - 2; ++x) {
        for (int y = 3; y < g.h - 1; ++y) {
            if (!g.floor(x, y + 1)) continue;
            bool clear = true;
            for (int dx = -1; dx <= 1 && clear; ++dx)
                for (int dy = 0; dy < 3 && clear; ++dy)
                    clear = g.air(x + dx, y - dy);
            if (!clear) continue;
            const int dxb = std::abs(x - samus_bx), dyb = std::abs(y - samus_by);
            if (dxb < min_spawn_blocks && dyb < min_spawn_blocks) continue;
            const bool reach = visited[y * g.w + x] != 0;
            // Strongly prefer reachable spots with good horizontal runway and
            // similar elevation, while still allowing fallback if a door separates
            // Samus temporarily.
            int score = (reach ? 500 : 0) + dxb * 4 - dyb * 6 +
                        static_cast<int>(next_rng() % 12u);
            if (g.floor(x - 2, y + 1) && g.floor(x + 2, y + 1)) score += 12;
            if (score > best_score) {
                best_score = score;
                best_x = x;
                best_y = y;
            }
        }
    }
    if (best_x < 0) return false;
    *out_bx = best_x;
    *out_by = best_y;
    return true;
}

}  // namespace mf_sax_ai
