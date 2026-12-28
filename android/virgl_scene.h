/* VirGL commands for two test pictures, as a guest's Mesa driver would send them.
 * The app's graphics check and the tiny guest share these. */
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* From virglrenderer's virgl_protocol.h, virgl_hw.h and p_defines.h. */
enum { CREATE = 1, BIND = 2, VIEWPORT = 4, FRAMEBUFFER = 5, VERTEX_BUFFERS = 6, CLEAR = 7,
       DRAW = 8, INLINE_WRITE = 9, BIND_SHADER = 31, LINK_SHADER = 52 };
enum { BLEND = 1, RASTERIZER = 2, DSA = 3, SHADER = 4, VERTEX_ELEMENTS = 5, SURFACE = 8 };
enum { BGRA = 1, FLOAT4 = 31, R8 = 64, RGBA = 67 };
enum { TARGET_BUFFER = 0, TARGET_2D = 2, STRIP = 5 };
enum { BIND_TARGET = 1 << 1, BIND_SAMPLER = 1 << 3, BIND_VERTEX = 1 << 4 };

enum { W = 1080, H = 2340, SMALL = 300, LAYERS = 6 };

struct vertex { float position[4], color[4]; };
enum { VERTEX_BYTES = (LAYERS + SMALL) * 4 * sizeof(struct vertex) };

static uint32_t cmd[65536], used, objects, vertex_resource;

static __attribute__((noreturn, format(printf, 1, 2))) void fail(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("FAIL: ");
    vprintf(format, args);
    printf("\n");
    exit(1);
}

static void put(uint32_t value) {
    if (used == sizeof(cmd) / sizeof(*cmd)) fail("command buffer is full");
    cmd[used++] = value;
}

static void putf(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    put(bits);
}

static void begin(uint32_t command, uint32_t object, uint32_t length) {
    put(command | object << 8 | length << 16);
}

/* Appends bytes, zero-padded to whole words. */
static void block(const void *data, uint32_t bytes) {
    uint32_t words = (bytes + 3) / 4;
    if (used + words > sizeof(cmd) / sizeof(*cmd)) fail("command buffer is full");
    memset(cmd + used, 0, words * 4);
    memcpy(cmd + used, data, bytes);
    used += words;
}

static void bind_new(uint32_t object) {
    begin(BIND, object, 1);
    put(objects);
}

static void shader(uint32_t stage, const char *text) {
    uint32_t bytes = strlen(text) + 1;
    begin(CREATE, SHADER, 5 + (bytes + 3) / 4);
    put(++objects);
    put(stage);
    put(bytes);
    put(300);
    put(0);
    block(text, bytes);
    begin(BIND_SHADER, 0, 2);
    put(objects);
    put(stage);
}

static void surface(uint32_t resource, uint32_t format) {
    begin(CREATE, SURFACE, 5);
    put(++objects);
    put(resource);
    put(format);
    put(0);
    put(0);
    begin(FRAMEBUFFER, 0, 3);
    put(1);
    put(0);
    put(objects);
}

static void clear(float r, float g, float b) {
    begin(CLEAR, 0, 8);
    put(1 << 2);
    putf(r);
    putf(g);
    putf(b);
    putf(1);
    put(0);
    put(0);
    put(0);
}

static void draw(uint32_t start) {
    begin(DRAW, 0, 12);
    put(start);
    put(4);
    put(STRIP);
    put(0);
    put(1);
    for (int i = 0; i < 5; ++i) put(0);
    put(~0u);
    put(0);
}

static void vertex_buffer(uint32_t offset) {
    begin(VERTEX_BUFFERS, 0, 3);
    put(sizeof(struct vertex));
    put(offset);
    put(vertex_resource);
}

static void write_vertices(const struct vertex *data, uint32_t bytes) {
    begin(INLINE_WRITE, 0, 11 + bytes / 4);
    put(vertex_resource);
    for (int i = 0; i < 7; ++i) put(0);
    put(bytes);
    put(1);
    put(1);
    block(data, bytes);
}

static void quad(struct vertex *v, float x0, float y0, float x1, float y1,
                 float r, float g, float b, float a) {
    float x[] = {x0, x1, x0, x1}, y[] = {y0, y0, y1, y1};
    for (int i = 0; i < 4; ++i)
        v[i] = (struct vertex){{x[i], y[i], 0, 1}, {r, g, b, a}};
}

static void state(void) {
    begin(CREATE, VERTEX_ELEMENTS, 9);
    put(++objects);
    for (int i = 0; i < 2; ++i) {
        put(i * 16);
        put(0);
        put(0);
        put(FLOAT4);
    }
    bind_new(VERTEX_ELEMENTS);
    uint32_t vertex = objects + 1;
    shader(0, "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR\n"
              "  0: MOV OUT[1], IN[1]\n  1: MOV OUT[0], IN[0]\n  2: END\n");
    shader(1, "FRAG\nDCL IN[0], COLOR, LINEAR\nDCL OUT[0], COLOR\n"
              "  0: MOV OUT[0], IN[0]\n  1: END\n");
    begin(LINK_SHADER, 0, 6);
    put(vertex);
    put(vertex + 1);
    for (int i = 0; i < 4; ++i) put(0);
    begin(CREATE, BLEND, 11);
    put(++objects);
    put(0);
    put(0);
    /* Normal alpha blending on all channels. */
    uint32_t alpha = 1 | 3 << 4 | 0x13 << 9 | 1 << 17 | 0x13 << 22 | 0xfu << 27;
    for (int i = 0; i < 8; ++i) put(i ? 0 : alpha);
    bind_new(BLEND);
    begin(CREATE, DSA, 5);
    put(++objects);
    for (int i = 0; i < 4; ++i) put(0);
    bind_new(DSA);
    begin(CREATE, RASTERIZER, 9);
    put(++objects);
    put(1 << 1 | 1 << 29 | 1 << 30);
    putf(1);
    put(0);
    put(0);
    putf(1);
    for (int i = 0; i < 3; ++i) put(0);
    bind_new(RASTERIZER);
    begin(VIEWPORT, 0, 7);
    put(0);
    for (int i = 0; i < 2; ++i) {
        putf(W / 2.0f);
        putf(H / 2.0f);
        putf(0.5f);
    }
}

/* Compares each channel, allowing for rounding. */
static void expect(const char *what, uint32_t got, uint32_t want) {
    for (int shift = 0; shift < 32; shift += 8)
        if (abs((int)(got >> shift & 255) - (int)(want >> shift & 255)) > 2)
            fail("%s: pixel is %08x instead of %08x", what, got, want);
}

/* Blue screen, a red square in the middle and half-transparent green over its right half. */
static void picture(void) {
    struct vertex v[8];
    quad(v, -.5f, -.5f, .5f, .5f, 1, 0, 0, 1);
    quad(v + 4, 0, -.5f, .5f, .5f, 0, 1, 0, .5f);
    write_vertices(v, sizeof(v));
    clear(0, 0, 1);
    vertex_buffer(0);
    draw(0);
    draw(4);
}

static void check(const char *what, const uint32_t *pixels, uint32_t stride, int bgra) {
    uint32_t red = bgra ? 0xffff0000 : 0xff0000ff, blue = bgra ? 0xff0000ff : 0xffff0000;
    uint32_t mixed = bgra ? 0xff808000 : 0xff008080;
    expect(what, pixels[(size_t)stride * 20 + 20], blue);
    expect(what, pixels[(size_t)stride * (H / 2) + W * 3 / 8], red);
    expect(what, pixels[(size_t)stride * (H / 2) + W * 5 / 8], mixed);
}

/* A busy app screen: full-screen layers, then many small items drawn one by one. */
static void busy_screen(int frame) {
    static struct vertex v[(LAYERS + SMALL) * 4];
    for (int i = 0; i < LAYERS; ++i)
        quad(v + i * 4, -1, -1, 1, 1, i / 6.0f, .5f, 1 - i / 6.0f, .4f);
    for (int i = 0; i < SMALL; ++i) {
        float x = -1 + (i % 15) / 7.5f, y = -1 + (i / 15 + (frame & 15) / 16.0f) / 10.0f;
        quad(v + (LAYERS + i) * 4, x, y, x + .12f, y + .08f, 1, i / 300.0f, 0, .8f);
    }
    write_vertices(v, sizeof(v));
    clear(0, 0, 0);
    for (int i = 0; i < LAYERS + SMALL; ++i) {
        vertex_buffer(i * 4 * sizeof(struct vertex));
        draw(0);
    }
}

static int compare(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
