#pragma once
#include <stdint.h>

#define DIAG_WAIT_AFTER_LAUNCH_SEC 180
#define DIAG_STAGE_COUNT 11

#define MODE_CARDINAL 0
#define MODE_DIAGONAL 1
#define MODE_CIRCLE   2
#define MODE_RAMP     3
#define MODE_FLICK    4

typedef struct {
    int index;
    char section_name[32];
    char title[48];
    float target_deg;
    float dir_x;
    float dir_y;
    int mode;
    int duration_ms;
    int push_pct;
} DiagStageSpec;

typedef struct {
    int completed;
    int duration_ms;
    uint8_t cmd_rx;
    uint8_t cmd_ry;
    int peak_push_pct;
    int user_marked_ms;
    float measured_deg_per_sec;
    int32_t phys_usb_dx;
    int32_t phys_usb_dy;
    uint32_t tick_count;
    uint32_t max_tick_us;
} DiagStageResult;

typedef struct {
    int rescan_seconds;
    int wheel_ms;
    int stick_deadzone;
    int square_deadzone;
    int cm_per_360;
    int mouse_dpi;
    int vertical_percent;
    int carry_ms;
    int smoothing_ms;
    int game_fps;
} DiagMeasuredKbm;

static inline float d_clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline uint8_t d_stick_byte(float v) {
    float c = d_clampf(v, -1.0f, 1.0f);
    int b = 128 + (int)(c * 127.0f + (c < 0.0f ? -0.5f : 0.5f));
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return (uint8_t)b;
}

// Pure C11 sin/cos approximation (no libm required for -nostdlib PS4 flat payload)
static inline float d_sinf(float x) {
    const float PI = 3.14159265f;
    const float TWO_PI = 6.28318530f;
    while (x > PI) x -= TWO_PI;
    while (x < -PI) x += TWO_PI;
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f + (x2 * x2) / 120.0f - (x2 * x2 * x2) / 5040.0f);
}

static inline float d_cosf(float x) {
    return d_sinf(x + 1.57079632f);
}

static inline void diag_eval_stage(
    const DiagStageSpec* st,
    float progress01,
    int vertical_percent,
    uint8_t* out_rx,
    uint8_t* out_ry,
    int* out_push_pct
) {
    float p = d_clampf(progress01, 0.0f, 1.0f);
    float nx = 0.0f, ny = 0.0f;

    if (st->mode == MODE_CARDINAL || st->mode == MODE_DIAGONAL) {
        float sc = (float)st->push_pct / 100.0f;
        nx = st->dir_x * sc;
        ny = st->dir_y * sc;
    } else if (st->mode == MODE_CIRCLE) {
        float theta = p * 6.28318530f;
        float sc = (float)st->push_pct / 100.0f;
        nx = d_cosf(theta) * sc;
        ny = d_sinf(theta) * sc;
    } else if (st->mode == MODE_RAMP) {
        nx = 0.05f + 0.95f * p;
        ny = 0.0f;
    } else if (st->mode == MODE_FLICK) {
        if (p < 0.32f) nx = 1.0f;
        else if (p < 0.44f) nx = 0.0f;
        else if (p < 0.76f) nx = -1.0f;
        else nx = 0.0f;
        ny = 0.0f;
    }

    if (st->mode == MODE_CARDINAL && (st->dir_y > 0.5f || st->dir_y < -0.5f)) {
        ny *= d_clampf((float)vertical_percent / 100.0f, 0.50f, 1.50f);
    }

    *out_rx = d_stick_byte(nx);
    *out_ry = d_stick_byte(ny);
    float mag2 = nx * nx + ny * ny;
    if (mag2 > 1.0f) mag2 = 1.0f;
    int pct = (int)(st->push_pct);
    if (st->mode == MODE_RAMP) pct = (int)(nx * 100.0f + 0.5f);
    if (st->mode == MODE_FLICK) pct = (nx == 0.0f) ? 0 : 100;
    *out_push_pct = pct;
}
