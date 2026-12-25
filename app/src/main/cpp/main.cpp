#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <unordered_map>
#include <vector>

namespace {
constexpr int H = 32, CS = 16, VIEW = 4;  // VIEW = jarak pandang (chunk)
enum Block : uint8_t { AIR, GRASS, DIRT, STONE, WOOD, LEAF, TYPES };
const float COL[TYPES][3] = {{0,0,0},{.33f,.68f,.25f},{.52f,.36f,.22f},{.52f,.52f,.55f},{.64f,.47f,.26f},{.16f,.47f,.18f}};

struct Chunk {
    uint8_t b[CS][H][CS] = {};
    GLuint vbo = 0;
    int count = 0;
    bool dirty = true, edited = false;
};
std::unordered_map<uint64_t, Chunk> chunks;
int seed = 0;
GLuint hud, prog;
EGLDisplay dpy = EGL_NO_DISPLAY;
EGLSurface surf = EGL_NO_SURFACE;
EGLContext ctx = EGL_NO_CONTEXT;
int sw = 1, sh = 1;
float px = 32, py = 30, pz = 32, vy = 0, yaw = 0, pitch = -0.4f;
bool ground = false, jumping = false;
int held = DIRT, moveId = -1, lookId = -1;
float ox, oy, mx, mz, lx, ly;

float hashf(int x, int z) {
    uint32_t n = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<float>(n & 0xffff) / 65535.f;
}
float noise(float x, float z) {
    int ix = static_cast<int>(floorf(x)), iz = static_cast<int>(floorf(z));
    float fx = x - ix, fz = z - iz;
    float a = hashf(ix, iz) + (hashf(ix + 1, iz) - hashf(ix, iz)) * fx;
    float b = hashf(ix, iz + 1) + (hashf(ix + 1, iz + 1) - hashf(ix, iz + 1)) * fx;
    return a + (b - a) * fz;
}

int floorDiv(int a) { return a >= 0 ? a / CS : (a + 1) / CS - 1; }

int height(int x, int z) {
    return 7 + static_cast<int>(noise((x + seed) / 14.f, z / 14.f) * 9 + noise(x / 5.f, (z + seed) / 5.f) * 3);
}

void generate(Chunk& ch, int cx, int cz) {
    int x0 = cx * CS, z0 = cz * CS;
    for (int x = 0; x < CS; x++)
        for (int z = 0; z < CS; z++) {
            int top = height(x0 + x, z0 + z);
            for (int y = 0; y <= top; y++) ch.b[x][y][z] = y == top ? GRASS : (y > top - 4 ? DIRT : STONE);
        }
    auto put = [&](int x, int y, int z, Block b) {
        x -= x0; z -= z0;
        if (x >= 0 && z >= 0 && x < CS && z < CS) ch.b[x][y][z] = b;
    };
    // pohon di tepi chunk tetangga ikut digambar supaya daunnya tidak terpotong
    for (int x = x0 - 2; x < x0 + CS + 2; x++)
        for (int z = z0 - 2; z < z0 + CS + 2; z++) {
            if (((x % 7) + 7) % 7 != 3 || ((z % 7) + 7) % 7 != 3 || hashf(x + seed, z) < .5f) continue;
            int y = height(x, z);
            for (int dx = -2; dx <= 2; dx++)
                for (int dz = -2; dz <= 2; dz++)
                    for (int dy = 3; dy <= 5; dy++)
                        if (abs(dx) + abs(dz) + (dy - 3) < 4) put(x + dx, y + dy, z + dz, LEAF);
            for (int i = 1; i <= 4; i++) put(x, y + i, z, WOOD);
        }
}

Chunk& chunkAt(int cx, int cz) {
    uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cz);
    auto r = chunks.try_emplace(key);
    if (r.second) generate(r.first->second, cx, cz);
    return r.first->second;
}

uint8_t& cell(int x, int y, int z) {
    int cx = floorDiv(x), cz = floorDiv(z);
    return chunkAt(cx, cz).b[x - cx * CS][y][z - cz * CS];
}

int get(int x, int y, int z) {
    if (y < 0) return STONE;
    return y >= H ? AIR : cell(x, y, z);
}

void vert(std::vector<float>& v, float x, float y, float z, const float* c, float s) {
    v.insert(v.end(), {x, y, z, c[0] * s, c[1] * s, c[2] * s});
}

void buildChunk(Chunk& ch, int cx, int cz) {
    static const int D[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    static const int Q[6][4][3] = {
        {{1,0,0},{1,1,0},{1,1,1},{1,0,1}}, {{0,0,0},{0,0,1},{0,1,1},{0,1,0}},
        {{0,1,0},{0,1,1},{1,1,1},{1,1,0}}, {{0,0,0},{1,0,0},{1,0,1},{0,0,1}},
        {{0,0,1},{1,0,1},{1,1,1},{0,1,1}}, {{0,0,0},{0,1,0},{1,1,0},{1,0,0}}};
    static const float SHADE[6] = {.8f, .8f, 1.f, .5f, .65f, .65f};
    std::vector<float> v;
    for (int x = cx * CS; x < (cx + 1) * CS; x++)
        for (int y = 0; y < H; y++)
            for (int z = cz * CS; z < (cz + 1) * CS; z++) {
                int b = get(x, y, z);
                if (b == AIR) continue;
                float tint = .9f + hashf(x + y * 31, z - y * 17) * .2f;
                for (int f = 0; f < 6; f++) {
                    if (get(x + D[f][0], y + D[f][1], z + D[f][2]) != AIR) continue;
                    for (int i : {0, 1, 2, 0, 2, 3})
                        vert(v, x + Q[f][i][0], y + Q[f][i][1], z + Q[f][i][2], COL[b], SHADE[f] * tint);
                }
            }
    if (!ch.vbo) glGenBuffers(1, &ch.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, ch.vbo);
    glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STATIC_DRAW);
    ch.count = static_cast<int>(v.size() / 6);
    ch.dirty = false;
}

void attribs(GLuint buf) {
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    for (int i = 0; i < 2; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(i * 3 * sizeof(float)));
    }
}

// Bangun chunk terdekat (maks 2 per frame), gambar, lalu buang yang jauh
void drawWorld() {
    int pcx = floorDiv(static_cast<int>(floorf(px))), pcz = floorDiv(static_cast<int>(floorf(pz)));
    int budget = 2;
    for (int r = 0; r <= VIEW; r++)
        for (int dx = -r; dx <= r; dx++)
            for (int dz = -r; dz <= r; dz++) {
                if (std::max(abs(dx), abs(dz)) != r) continue;
                Chunk& ch = chunkAt(pcx + dx, pcz + dz);
                if (ch.dirty && budget > 0) { buildChunk(ch, pcx + dx, pcz + dz); budget--; }
                if (!ch.vbo) continue;
                attribs(ch.vbo);
                glDrawArrays(GL_TRIANGLES, 0, ch.count);
            }
    for (auto it = chunks.begin(); it != chunks.end();) {
        int cx = static_cast<int32_t>(it->first >> 32), cz = static_cast<int32_t>(it->first);
        if (std::max(abs(cx - pcx), abs(cz - pcz)) <= VIEW + 2) { ++it; continue; }
        Chunk& ch = it->second;
        if (ch.vbo) glDeleteBuffers(1, &ch.vbo);
        ch.vbo = 0;
        ch.dirty = true;
        if (ch.edited) ++it;  // perubahan pemain tetap disimpan di memori
        else it = chunks.erase(it);
    }
}

bool collides() {
    for (int x = static_cast<int>(floorf(px - .3f)); x <= static_cast<int>(floorf(px + .3f)); x++)
        for (int y = static_cast<int>(floorf(py)); y <= static_cast<int>(floorf(py + 1.7f)); y++)
            for (int z = static_cast<int>(floorf(pz - .3f)); z <= static_cast<int>(floorf(pz + .3f)); z++)
                if (get(x, y, z) != AIR) return true;
    return false;
}

void update(float dt) {
    float s = sinf(yaw), c = cosf(yaw), speed = 4.5f * dt;
    float dx = (c * mx - s * mz) * speed, dz = (s * mx + c * mz) * speed;
    px += dx; if (collides()) px -= dx;
    pz += dz; if (collides()) pz -= dz;
    if (jumping && ground) vy = 8;
    vy = std::max(vy - 22 * dt, -20.f);
    py += vy * dt;
    ground = false;
    if (collides()) { py -= vy * dt; ground = vy < 0; vy = 0; }
}

void edit(bool place) {
    float dx = sinf(yaw) * cosf(pitch), dy = sinf(pitch), dz = -cosf(yaw) * cosf(pitch);
    int ax = -1, ay = -1, az = -1;
    for (float t = 0; t < 5; t += .02f) {
        int x = static_cast<int>(floorf(px + dx * t));
        int y = static_cast<int>(floorf(py + 1.6f + dy * t));
        int z = static_cast<int>(floorf(pz + dz * t));
        if (y < 0) return;
        if (get(x, y, z) == AIR) { ax = x; ay = y; az = z; continue; }
        if (place) {
            if (ax < 0 || ay >= H) return;
            cell(ax, ay, az) = static_cast<uint8_t>(held);
            if (collides()) { cell(ax, ay, az) = AIR; return; }
            x = ax; z = az;
        } else {
            cell(x, y, z) = AIR;
        }
        chunkAt(floorDiv(x), floorDiv(z)).edited = true;
        for (int i = -1; i <= 1; i++) {
            chunkAt(floorDiv(x + i), floorDiv(z)).dirty = true;
            chunkAt(floorDiv(x), floorDiv(z + i)).dirty = true;
        }
        return;
    }
}

// Tombol: 0 lompat, 1 hancurkan, 2 pasang, 3 ganti blok
void button(int i, float& x, float& y, float& s) {
    s = sh * .16f;
    x = sw - s * (i == 0 || i == 3 ? 1.4f : 2.7f);
    y = sh - s * (i < 2 ? 1.4f : 2.7f);
}

int32_t onInput(android_app*, AInputEvent* e) {
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e), type = action & AMOTION_EVENT_ACTION_MASK;
    size_t idx = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    if (type == AMOTION_EVENT_ACTION_MOVE) {
        for (size_t i = 0; i < AMotionEvent_getPointerCount(e); i++) {
            int id = AMotionEvent_getPointerId(e, i);
            float x = AMotionEvent_getX(e, i), y = AMotionEvent_getY(e, i);
            if (id == moveId) {
                float r = sh * .15f;
                mx = std::clamp((x - ox) / r, -1.f, 1.f);
                mz = std::clamp((y - oy) / r, -1.f, 1.f);
            } else if (id == lookId) {
                yaw += (x - lx) * 3.f / sh;
                pitch = std::clamp(pitch - (y - ly) * 3.f / sh, -1.5f, 1.5f);
                lx = x; ly = y;
            }
        }
        return 1;
    }
    int id = AMotionEvent_getPointerId(e, idx);
    float x = AMotionEvent_getX(e, idx), y = AMotionEvent_getY(e, idx);
    if (type == AMOTION_EVENT_ACTION_DOWN || type == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        for (int i = 0; i < 4; i++) {
            float bx, by, s;
            button(i, bx, by, s);
            if (x < bx || x > bx + s || y < by || y > by + s) continue;
            if (i == 0) jumping = true;
            else if (i == 3) held = held % (TYPES - 1) + 1;
            else edit(i == 2);
            return 1;
        }
        if (x < sw / 2.f) { moveId = id; ox = x; oy = y; }
        else { lookId = id; lx = x; ly = y; }
    } else {
        bool all = type == AMOTION_EVENT_ACTION_UP || type == AMOTION_EVENT_ACTION_CANCEL;
        if (all || id == moveId) { moveId = -1; mx = mz = 0; }
        if (all || id == lookId) lookId = -1;
        float bx, by, s;
        button(0, bx, by, s);
        if (all || (x >= bx && y >= by)) jumping = false;
    }
    return 1;
}

GLuint shader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    return s;
}

void initGL(ANativeWindow* win) {
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, nullptr, nullptr);
    const EGLint attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_DEPTH_SIZE, 16, EGL_NONE};
    const EGLint cattr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig cfg;
    EGLint n;
    eglChooseConfig(dpy, attr, &cfg, 1, &n);
    surf = eglCreateWindowSurface(dpy, cfg, win, nullptr);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, cattr);
    eglMakeCurrent(dpy, surf, surf, ctx);
    const char* vs = R"(#version 300 es
layout(location=0) in vec3 p; layout(location=1) in vec3 c;
uniform vec3 cam; uniform vec2 rot; uniform float asp; uniform int ui;
out vec3 col;
void main(){
  col = c;
  if (ui == 1) { gl_Position = vec4(p, 1.0); return; }
  vec3 q = p - cam;
  float cy = cos(rot.x), sy = sin(rot.x), cp = cos(rot.y), sp = sin(rot.y);
  q = vec3(q.x*cy + q.z*sy, q.y, -q.x*sy + q.z*cy);
  q = vec3(q.x, q.y*cp + q.z*sp, -q.y*sp + q.z*cp);
  gl_Position = vec4(q.x*1.3/asp, q.y*1.3, -q.z*1.001 - 0.2, -q.z);
})";
    const char* fs = R"(#version 300 es
precision mediump float; in vec3 col; out vec4 o;
void main(){ o = vec4(col, 1.0); })";
    prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER, vs));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER, fs));
    glLinkProgram(prog);
    glGenBuffers(1, &hud);
    for (auto& c : chunks) { c.second.vbo = 0; c.second.dirty = true; }
}

void termGL() {
    if (dpy == EGL_NO_DISPLAY) return;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    dpy = EGL_NO_DISPLAY;
    moveId = lookId = -1;
    mx = mz = 0;
    jumping = false;
}

void rect(std::vector<float>& v, float x, float y, float w, float h, const float* c) {
    float x0 = x / sw * 2 - 1, x1 = (x + w) / sw * 2 - 1, y0 = 1 - y / sh * 2, y1 = 1 - (y + h) / sh * 2;
    const float p[6][2] = {{x0,y0},{x1,y0},{x1,y1},{x0,y0},{x1,y1},{x0,y1}};
    for (auto& q : p) vert(v, q[0], q[1], 0, c, 1);
}

void draw() {
    eglQuerySurface(dpy, surf, EGL_WIDTH, &sw);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &sh);
    glViewport(0, 0, sw, sh);
    glClearColor(.55f, .75f, .95f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glUseProgram(prog);
    glUniform3f(glGetUniformLocation(prog, "cam"), px, py + 1.6f, pz);
    glUniform2f(glGetUniformLocation(prog, "rot"), yaw, pitch);
    glUniform1f(glGetUniformLocation(prog, "asp"), static_cast<float>(sw) / sh);
    glUniform1i(glGetUniformLocation(prog, "ui"), 0);
    drawWorld();
    std::vector<float> v;
    const float white[3] = {1, 1, 1}, red[3] = {.85f, .2f, .2f}, yellow[3] = {.95f, .8f, .2f};
    const float* bc[4] = {white, red, COL[held], yellow};
    for (int i = 0; i < 4; i++) {
        float x, y, s;
        button(i, x, y, s);
        rect(v, x, y, s, s, bc[i]);
    }
    rect(v, sw / 2.f - 12, sh / 2.f - 2, 24, 4, white);
    rect(v, sw / 2.f - 2, sh / 2.f - 12, 4, 24, white);
    glDisable(GL_DEPTH_TEST);
    glUniform1i(glGetUniformLocation(prog, "ui"), 1);
    glBindBuffer(GL_ARRAY_BUFFER, hud);
    glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STREAM_DRAW);
    attribs(hud);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<int>(v.size() / 6));
    eglSwapBuffers(dpy, surf);
}

void onCmd(android_app* app, int32_t cmd) {
    if (cmd == APP_CMD_INIT_WINDOW && app->window) initGL(app->window);
    else if (cmd == APP_CMD_TERM_WINDOW) termGL();
}

double now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
}  // namespace

void android_main(android_app* app) {
    app->onAppCmd = onCmd;
    app->onInputEvent = onInput;
    seed = static_cast<int>(time(nullptr) % 1000);
    py = H;
    double last = now();
    while (true) {
        int events;
        android_poll_source* source;
        while (ALooper_pollOnce(dpy != EGL_NO_DISPLAY ? 0 : -1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) { termGL(); return; }
        }
        double t = now();
        float dt = std::min(static_cast<float>(t - last), .05f);
        last = t;
        if (dpy != EGL_NO_DISPLAY) { update(dt); draw(); }
    }
}
