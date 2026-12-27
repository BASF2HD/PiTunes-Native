#include "GlShelf.h"
#include "HardwareCapabilities.h"

#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QSet>
#include <QSurfaceFormat>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace PiTunes {
namespace {

constexpr GLenum kGlTextureMaxAnisotropyExt = 0x84FE;
constexpr GLenum kGlMaxTextureMaxAnisotropyExt = 0x84FF;

struct GlVertex {
    float x, y, z, rhw;
    float u, v;
    float r, g, b, a;
};

// CoverFlow projects around the vertical axis, so the height of each vertical
// edge is proportional to 1/w. Passing rhw = edgeHeight / normal lets the GPU
// perform exact perspective-correct UV interpolation without a diagonal seam.
void appendBand(std::vector<GlVertex> &out, const QPolygonF &quad, float top, float bottom,
                int topLight, int bottomLight, int topAlpha, int bottomAlpha, bool reflected,
                float originU, float originV, float scaleU, float scaleV,
                float leftZ, float rightZ, bool snapPixels) {
    if (quad.size() < 4) return;
    const double left = quad[3].y() - quad[0].y();
    const double right = quad[2].y() - quad[1].y();
    const double normal = std::max(1e-4, (left + right) * 0.5);
    const auto makeVertex = [&](int edge, float t, int light, int alpha) -> GlVertex {
        const int end = edge ? 2 : 3;
        const QPointF p = quad[edge] + (quad[end] - quad[edge]) * double(t);
        const float px = snapPixels ? float(std::round(p.x())) : float(p.x());
        const float py = snapPixels ? float(std::round(p.y())) : float(p.y());
        const float u = originU + float(edge) * scaleU;
        const float v = originV + (reflected ? 1.f - 0.5f * t : t) * scaleV;
        const float rhw = float(std::max(1e-4, (edge ? right : left) / normal));
        const float c = float(light) / 255.f;
        const float a = float(alpha) / 255.f;
        return GlVertex{px, py, edge ? rightZ : leftZ, rhw, u, v, c, c, c, a};
    };
    const GlVertex v0 = makeVertex(0, top, topLight, topAlpha);
    const GlVertex v1 = makeVertex(1, top, topLight, topAlpha);
    const GlVertex v2 = makeVertex(0, bottom, bottomLight, bottomAlpha);
    const GlVertex v3 = makeVertex(1, bottom, bottomLight, bottomAlpha);
    out.push_back(v0);
    out.push_back(v1);
    out.push_back(v2);
    out.push_back(v2);
    out.push_back(v1);
    out.push_back(v3);
}

int nextPowerOfTwo(int value) {
    int n = 1;
    while (n < value && n < 8192) n <<= 1;
    return n;
}

const char *kCompatVertShader = R"(
#ifdef GL_ES
precision highp float;
#endif
attribute vec3 a_pos;
attribute float a_rhw;
attribute vec2 a_uv;
attribute vec4 a_color;
uniform vec2 u_viewport;
varying vec2 v_uv;
varying vec4 v_color;
void main() {
    float w = 1.0 / max(a_rhw, 0.0001);
    vec2 ndc = vec2((a_pos.x / max(u_viewport.x, 1.0)) * 2.0 - 1.0,
                    1.0 - (a_pos.y / max(u_viewport.y, 1.0)) * 2.0);
    float ndcZ = clamp(a_pos.z, 0.0, 1.0) * 2.0 - 1.0;
    gl_Position = vec4(ndc * w, ndcZ * w, w);
    v_uv = a_uv;
    v_color = a_color;
}
)";

const char *kCompatFragShader = R"(
#ifdef GL_ES
precision mediump float;
#endif
uniform sampler2D u_tex;
varying vec2 v_uv;
varying vec4 v_color;
void main() {
    vec4 tex = texture2D(u_tex, v_uv);
    gl_FragColor = tex * v_color;
}
)";

const char *kCoreVertShader = R"(
#version 150 core
in vec3 a_pos;
in float a_rhw;
in vec2 a_uv;
in vec4 a_color;
uniform vec2 u_viewport;
out vec2 v_uv;
out vec4 v_color;
void main() {
    float w = 1.0 / max(a_rhw, 0.0001);
    vec2 ndc = vec2((a_pos.x / max(u_viewport.x, 1.0)) * 2.0 - 1.0,
                    1.0 - (a_pos.y / max(u_viewport.y, 1.0)) * 2.0);
    float ndcZ = clamp(a_pos.z, 0.0, 1.0) * 2.0 - 1.0;
    gl_Position = vec4(ndc * w, ndcZ * w, w);
    v_uv = a_uv;
    v_color = a_color;
}
)";

const char *kCoreFragShader = R"(
#version 150 core
uniform sampler2D u_tex;
in vec2 v_uv;
in vec4 v_color;
out vec4 fragColor;
void main() {
    vec4 tex = texture(u_tex, v_uv);
    fragColor = tex * v_color;
}
)";

} // namespace

struct GlShelf::Data {
    struct Texture {
        GLuint id = 0;
        qint64 bytes = 0;
        quint64 touched = 0;
        float originU = 0.f, originV = 0.f;
        float scaleU = 1.f, scaleV = 1.f;
        bool mipmapped = false;
    };

    QOpenGLFunctions fn;
    QOpenGLShaderProgram program;
    QOpenGLVertexArrayObject vao;
    bool useVao = false;
    GLuint vbo = 0;
    int locPos = -1, locRhw = -1, locUv = -1, locColor = -1;
    int locViewport = -1, locTex = -1;
    int maxTextureSize = 2048;
    float maxAnisotropy = 1.f;
    bool hasDepthBuffer = false;
    bool isGles = false;
    bool legacyGpu = false;
    bool supportsNpotMipmaps = false;
    std::map<qint64, Texture> textures;
    quint64 frame = 0;
    qint64 budget = 24ll * 1024 * 1024;
    std::vector<GlVertex> vertexScratch;
    std::vector<uint32_t> uploadScratch;
    std::vector<uint32_t> mipScratch;
};

GlShelf::GlShelf() = default;
GlShelf::~GlShelf() { release(); }

bool GlShelf::ready() const { return d != nullptr; }

qint64 GlShelf::recommendedTextureBudgetBytes(const QJsonObject &systemCaps) {
    const double physBytes = systemCaps.value("physicalMemoryBytes").toDouble();
    const double availBytes = systemCaps.value("availableMemoryBytes").toDouble();
    constexpr double kMiB = 1024.0 * 1024.0;
    if (physBytes > 0.0 && physBytes <= 640.0 * kMiB) {
        // 512 MiB boards (e.g. Raspberry Pi Zero 2 W): keep GPU texture VRAM compact.
        return 16ll * 1024 * 1024;
    }
    if (physBytes > 0.0 && physBytes <= 1280.0 * kMiB) {
        // 1 GiB boards (e.g. Pi 3 / Intel Atom N270/N280): match D3dShelf's 48 MiB
        // budget so full shelves stay resident without eviction thrashing.
        return 48ll * 1024 * 1024;
    }
    const double basis = availBytes > 0.0 ? availBytes : physBytes;
    if (basis > 0.0) {
        return std::clamp<qint64>(qint64(basis / 24.0), 48ll * 1024 * 1024, 96ll * 1024 * 1024);
    }
    return 48ll * 1024 * 1024;
}

void GlShelf::release() {
    if (!d) return;
    if (QOpenGLContext::currentContext()) {
        for (const auto &entry : d->textures) {
            if (entry.second.id) d->fn.glDeleteTextures(1, &entry.second.id);
        }
        if (d->vbo) {
            d->fn.glDeleteBuffers(1, &d->vbo);
            d->vbo = 0;
        }
        if (d->useVao && d->vao.isCreated()) d->vao.destroy();
        d->program.removeAllShaders();
    }
    d->textures.clear();
    d.reset();
    backend.clear();
}

bool GlShelf::initialize(QOpenGLContext *context, const QJsonObject &systemCaps) {
    release();
    failure.clear();
    adapter.clear();
    capabilities = systemCaps;
    if (!context || !context->isValid()) {
        failure = "OpenGL context unavailable";
        return false;
    }

    auto state = std::make_unique<Data>();
    state->fn.initializeOpenGLFunctions();
    state->isGles = context->isOpenGLES();

    const auto glString = [&](GLenum name) {
        const auto *s = state->fn.glGetString(name);
        return s ? QString::fromLatin1(reinterpret_cast<const char *>(s)) : QString();
    };
    const QString renderer = glString(GL_RENDERER);
    const QString vendor = glString(GL_VENDOR);
    const QString version = glString(GL_VERSION);
    adapter = renderer.isEmpty() ? QString("Unavailable") : renderer;

    capabilities["adapter"] = adapter;
    capabilities["graphicsVendor"] = vendor;
    capabilities["graphicsVersion"] = version;
    capabilities["openGLES"] = state->isGles;
    const bool software = isSoftwareGraphicsRenderer(renderer);
    const bool legacyFixedFunction = isLegacyFixedFunctionGlRenderer(renderer);
    state->legacyGpu = legacyFixedFunction;
    capabilities["softwareRenderer"] = software;
    capabilities["legacyFixedFunctionRenderer"] = legacyFixedFunction;

    if (software) {
        failure = "Software OpenGL renderer";
        capabilities["initialised"] = false;
        capabilities["backend"] = "QPainter";
        capabilities["fallback"] = failure;
        return false;
    }

    const auto fmt = context->format();
    const bool coreProfile = !state->isGles &&
        fmt.profile() == QSurfaceFormat::CoreProfile &&
        (fmt.majorVersion() > 3 || (fmt.majorVersion() == 3 && fmt.minorVersion() >= 2));

    if (!state->program.addShaderFromSourceCode(QOpenGLShader::Vertex,
                                                coreProfile ? kCoreVertShader : kCompatVertShader) ||
        !state->program.addShaderFromSourceCode(QOpenGLShader::Fragment,
                                                coreProfile ? kCoreFragShader : kCompatFragShader) ||
        !state->program.link()) {
        failure = "OpenGL shader link failed: " + state->program.log().trimmed().left(160);
        capabilities["initialised"] = false;
        capabilities["backend"] = "QPainter";
        capabilities["fallback"] = failure;
        return false;
    }

    state->locPos = state->program.attributeLocation("a_pos");
    state->locRhw = state->program.attributeLocation("a_rhw");
    state->locUv = state->program.attributeLocation("a_uv");
    state->locColor = state->program.attributeLocation("a_color");
    state->locViewport = state->program.uniformLocation("u_viewport");
    state->locTex = state->program.uniformLocation("u_tex");
    if (state->locPos < 0 || state->locRhw < 0 || state->locUv < 0 || state->locColor < 0 ||
        state->locViewport < 0 || state->locTex < 0) {
        failure = "OpenGL shader attribute/uniform lookup failed";
        capabilities["initialised"] = false;
        capabilities["backend"] = "QPainter";
        capabilities["fallback"] = failure;
        return false;
    }

    if (coreProfile && state->vao.create()) {
        state->useVao = true;
    }
    state->fn.glGenBuffers(1, &state->vbo);
    if (!state->vbo) {
        failure = "Could not allocate OpenGL vertex buffer";
        capabilities["initialised"] = false;
        capabilities["backend"] = "QPainter";
        capabilities["fallback"] = failure;
        return false;
    }

    GLint maxTex = 2048;
    state->fn.glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    state->maxTextureSize = qBound(512, int(maxTex), 8192);

    GLint depthBits = 0;
    state->fn.glGetIntegerv(GL_DEPTH_BITS, &depthBits);
    const int reportedDepth = qMax(int(depthBits), fmt.depthBufferSize());
    state->hasDepthBuffer = reportedDepth >= 16;

    state->maxAnisotropy = 1.f;
    if (!state->legacyGpu &&
        context->hasExtension(QByteArrayLiteral("GL_EXT_texture_filter_anisotropic"))) {
        GLfloat maxAniso = 1.f;
        state->fn.glGetFloatv(kGlMaxTextureMaxAnisotropyExt, &maxAniso);
        if (std::isfinite(maxAniso) && maxAniso > 1.f) {
            state->maxAnisotropy = std::clamp(float(maxAniso), 1.f, 8.f);
        }
    }

    state->supportsNpotMipmaps = (!state->isGles &&
        (fmt.majorVersion() > 2 || context->hasExtension(QByteArrayLiteral("GL_ARB_texture_non_power_of_two")))) ||
        (state->isGles && context->hasExtension(QByteArrayLiteral("GL_OES_texture_npot")));

    state->budget = recommendedTextureBudgetBytes(systemCaps);
    backend = state->isGles ? QString("OpenGL ES GPU") : QString("OpenGL GPU");
    capabilities["backend"] = backend;
    capabilities["initialised"] = true;
    capabilities["depthBuffer"] = state->hasDepthBuffer;
    capabilities["depthBits"] = int(depthBits);
    capabilities["maximumTextureWidth"] = state->maxTextureSize;
    capabilities["maximumTextureHeight"] = state->maxTextureSize;
    capabilities["maxAnisotropy"] = double(state->maxAnisotropy);
    capabilities["mipmaps"] = true;
    capabilities["npotTextures"] = state->supportsNpotMipmaps;
    capabilities["textureBudgetBytes"] = double(state->budget);
    capabilities["fallback"] = QString();

    d = std::move(state);
    return true;
}

bool GlShelf::draw(QSize viewportPixels, const QVector<Card> &cards,
                   const QVector<QImage> &art, Counters &counters) {
    if (!d || viewportPixels.width() <= 0 || viewportPixels.height() <= 0) return false;

    auto &fn = d->fn;
    ++d->frame;

    QSet<qint64> needed;
    for (const auto &card : cards) {
        if (card.art >= 0 && card.art < art.size()) needed.insert(art.at(card.art).cacheKey());
    }

    qint64 allocated = 0;
    for (const auto &entry : d->textures) allocated += entry.second.bytes;

    fn.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    for (const auto &card : cards) {
        if (card.art < 0 || card.art >= art.size()) continue;
        const auto &source = art.at(card.art);
        if (source.isNull() || source.width() <= 0 || source.height() <= 0) continue;
        const auto key = source.cacheKey();
        auto found = d->textures.find(key);
        if (found != d->textures.end()) {
            found->second.touched = d->frame;
            continue;
        }

        const bool featherBorder = !card.overlay;
        const int pad = featherBorder ? 1 : 0;
        QImage prepared = source;
        if (prepared.width() + pad * 2 > d->maxTextureSize ||
            prepared.height() + pad * 2 > d->maxTextureSize) {
            const int limit = qMax(64, d->maxTextureSize - pad * 2);
            prepared = prepared.scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        const QImage rgba = prepared.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        const int rawWidth = rgba.width() + pad * 2;
        const int rawHeight = rgba.height() + pad * 2;
        const int width = qMin(d->maxTextureSize,
                               d->supportsNpotMipmaps ? rawWidth : nextPowerOfTwo(rawWidth));
        const int height = qMin(d->maxTextureSize,
                                d->supportsNpotMipmaps ? rawHeight : nextPowerOfTwo(rawHeight));
        const bool mipmapped = !card.overlay;
        const qint64 bytes = mipmapped
            ? (qint64(width) * height * 16 / 3)
            : (qint64(width) * height * 4);

        while (allocated + bytes > d->budget) {
            auto victim = d->textures.end();
            for (auto it = d->textures.begin(); it != d->textures.end(); ++it) {
                if (!needed.contains(it->first) &&
                    (victim == d->textures.end() || it->second.touched < victim->second.touched)) {
                    victim = it;
                }
            }
            if (victim == d->textures.end()) break;
            if (victim->second.id) fn.glDeleteTextures(1, &victim->second.id);
            allocated -= victim->second.bytes;
            d->textures.erase(victim);
        }

        d->uploadScratch.assign(size_t(width) * size_t(height), 0u);
        const int copyW = qMin(rgba.width(), width - pad * 2);
        const int copyH = qMin(rgba.height(), height - pad * 2);
        for (int y = 0; y < height; ++y) {
            uint32_t *dst = d->uploadScratch.data() + size_t(y) * size_t(width);
            if (featherBorder) {
                if (y == 0 || y > copyH) continue;
                const auto *src = reinterpret_cast<const uint32_t *>(rgba.constScanLine(y - 1));
                std::memcpy(dst + 1, src, size_t(copyW) * 4);
            } else {
                const int sy = qMin(y, copyH - 1);
                const auto *src = reinterpret_cast<const uint32_t *>(rgba.constScanLine(sy));
                std::memcpy(dst, src, size_t(copyW) * 4);
                if (copyW < width) std::fill(dst + copyW, dst + width, src[copyW - 1]);
            }
        }

        GLuint texId = 0;
        fn.glGenTextures(1, &texId);
        if (!texId) {
            failure = "glGenTextures returned 0";
            return false;
        }
        fn.glBindTexture(GL_TEXTURE_2D, texId);
        fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        fn.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
                        GL_RGBA, GL_UNSIGNED_BYTE, d->uploadScratch.data());
        if (mipmapped) {
            // Generate mipmap chain on CPU (matching D3dShelf) to avoid GPU FBO
            // blit hangs on legacy Mesa drivers such as Intel i915 (945GME).
            int prevW = width;
            int prevH = height;
            GLint level = 1;
            while (prevW > 1 || prevH > 1) {
                const int lw = qMax(1, prevW / 2);
                const int lh = qMax(1, prevH / 2);
                d->mipScratch.resize(size_t(lw) * size_t(lh));
                const uint32_t *srcBase = d->uploadScratch.data();
                uint32_t *dstBase = d->mipScratch.data();
                for (int y = 0; y < lh; ++y) {
                    const int sy0 = y * 2;
                    const int sy1 = qMin(sy0 + 1, prevH - 1);
                    const uint32_t *r0 = srcBase + size_t(sy0) * size_t(prevW);
                    const uint32_t *r1 = srcBase + size_t(sy1) * size_t(prevW);
                    uint32_t *out = dstBase + size_t(y) * size_t(lw);
                    for (int x = 0; x < lw; ++x) {
                        const int sx0 = x * 2;
                        const int sx1 = qMin(sx0 + 1, prevW - 1);
                        const uint32_t p00 = r0[sx0], p10 = r0[sx1], p01 = r1[sx0], p11 = r1[sx1];
                        const uint32_t c0 = (((p00 & 0xFFu) + (p10 & 0xFFu) + (p01 & 0xFFu) + (p11 & 0xFFu) + 2u) >> 2);
                        const uint32_t c1 = ((((p00 >> 8) & 0xFFu) + ((p10 >> 8) & 0xFFu) + ((p01 >> 8) & 0xFFu) + ((p11 >> 8) & 0xFFu) + 2u) >> 2);
                        const uint32_t c2 = ((((p00 >> 16) & 0xFFu) + ((p10 >> 16) & 0xFFu) + ((p01 >> 16) & 0xFFu) + ((p11 >> 16) & 0xFFu) + 2u) >> 2);
                        const uint32_t c3 = ((((p00 >> 24) & 0xFFu) + ((p10 >> 24) & 0xFFu) + ((p01 >> 24) & 0xFFu) + ((p11 >> 24) & 0xFFu) + 2u) >> 2);
                        out[x] = c0 | (c1 << 8) | (c2 << 16) | (c3 << 24);
                    }
                }
                fn.glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA, lw, lh, 0,
                                GL_RGBA, GL_UNSIGNED_BYTE, d->mipScratch.data());
                d->uploadScratch.swap(d->mipScratch);
                prevW = lw;
                prevH = lh;
                ++level;
            }
            fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                               d->legacyGpu ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
            fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            if (d->maxAnisotropy > 1.f) {
                fn.glTexParameterf(GL_TEXTURE_2D, kGlTextureMaxAnisotropyExt, d->maxAnisotropy);
            }
        } else {
            fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            fn.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }

        Data::Texture tex;
        tex.id = texId;
        tex.bytes = bytes;
        tex.touched = d->frame;
        tex.mipmapped = mipmapped;
        if (featherBorder) {
            tex.originU = 0.5f / float(width);
            tex.originV = 0.5f / float(height);
            tex.scaleU = float(copyW + 1) / float(width);
            // Keep bottom seam flush with artwork so reflection joins seamlessly.
            tex.scaleV = float(copyH + 0.5f) / float(height);
        } else {
            tex.originU = 0.f;
            tex.originV = 0.f;
            tex.scaleU = float(copyW) / float(width);
            tex.scaleV = float(copyH) / float(height);
        }
        d->textures[key] = tex;
        allocated += bytes;
    }

    counters = {};
    counters.textures = int(d->textures.size());
    counters.textureBytes = allocated;

    fn.glViewport(0, 0, viewportPixels.width(), viewportPixels.height());
    fn.glDisable(GL_SCISSOR_TEST);
    fn.glDisable(GL_CULL_FACE);
    fn.glClearColor(0.f, 0.f, 0.f, 1.f);
    fn.glClearDepthf(1.f);
    fn.glDepthMask(GL_TRUE);
    fn.glClear(GL_COLOR_BUFFER_BIT | (d->hasDepthBuffer ? GL_DEPTH_BUFFER_BIT : 0u));

    if (!d->program.bind()) {
        failure = "Could not bind OpenGL shader program";
        return false;
    }
    if (d->useVao) d->vao.bind();
    fn.glBindBuffer(GL_ARRAY_BUFFER, d->vbo);
    fn.glUniform2f(d->locViewport, float(viewportPixels.width()), float(viewportPixels.height()));
    fn.glUniform1i(d->locTex, 0);
    fn.glActiveTexture(GL_TEXTURE0);

    fn.glEnableVertexAttribArray(GLuint(d->locPos));
    fn.glEnableVertexAttribArray(GLuint(d->locRhw));
    fn.glEnableVertexAttribArray(GLuint(d->locUv));
    fn.glEnableVertexAttribArray(GLuint(d->locColor));

    const auto stride = GLsizei(sizeof(GlVertex));
    fn.glVertexAttribPointer(GLuint(d->locPos), 3, GL_FLOAT, GL_FALSE, stride,
                             reinterpret_cast<const void *>(offsetof(GlVertex, x)));
    fn.glVertexAttribPointer(GLuint(d->locRhw), 1, GL_FLOAT, GL_FALSE, stride,
                             reinterpret_cast<const void *>(offsetof(GlVertex, rhw)));
    fn.glVertexAttribPointer(GLuint(d->locUv), 2, GL_FLOAT, GL_FALSE, stride,
                             reinterpret_cast<const void *>(offsetof(GlVertex, u)));
    fn.glVertexAttribPointer(GLuint(d->locColor), 4, GL_FLOAT, GL_FALSE, stride,
                             reinterpret_cast<const void *>(offsetof(GlVertex, r)));

    struct DrawSpan {
        GLuint texId = 0;
        GLint first = 0;
        GLsizei count = 0;
        bool reflected = false;
        bool useZ = false;
        bool depthTest = false;
    };
    std::vector<DrawSpan> spans;
    spans.reserve(size_t(cards.size()) * 2);
    d->vertexScratch.clear();
    for (const bool reflected : {true, false}) {
        for (const auto &card : cards) {
            if (reflected && card.reflection.isEmpty()) continue;
            if (card.art < 0 || card.art >= art.size()) continue;
            const auto found = d->textures.find(art.at(card.art).cacheKey());
            if (found == d->textures.end() || !found->second.id) continue;
            const auto &tex = found->second;

            const float fade = card.overlay ? 1.f : std::clamp(card.brightness, 0.f, 1.f);
            const auto lit = [fade](int base) { return int(base * fade + 0.5f); };
            const float lz = std::clamp(card.leftZ, 0.f, 1.f);
            const float rz = std::clamp(card.rightZ, 0.f, 1.f);

            const GLint first = GLint(d->vertexScratch.size());
            if (reflected) {
                appendBand(d->vertexScratch, card.reflection, 0.f, 0.40f, lit(102), lit(82), 255, 255, true,
                           tex.originU, tex.originV, tex.scaleU, tex.scaleV, lz, rz, false);
                appendBand(d->vertexScratch, card.reflection, 0.40f, 0.66f, lit(82), lit(62), 255, 255, true,
                           tex.originU, tex.originV, tex.scaleU, tex.scaleV, lz, rz, false);
                appendBand(d->vertexScratch, card.reflection, 0.66f, 1.f, lit(62), 0, 255, 255, true,
                           tex.originU, tex.originV, tex.scaleU, tex.scaleV, lz, rz, false);
            } else {
                appendBand(d->vertexScratch, card.face, 0.f, 1.f, lit(255), lit(255), lit(255), lit(255), false,
                           tex.originU, tex.originV, tex.scaleU, tex.scaleV, lz, rz, card.overlay);
            }
            const GLsizei count = GLsizei(d->vertexScratch.size()) - first;
            if (count <= 0) continue;
            spans.push_back({tex.id, first, count, reflected, !card.overlay && d->hasDepthBuffer, card.depthTest});
        }
    }

    if (!d->vertexScratch.empty()) {
        // Upload the entire frame's geometry in one buffer call to avoid
        // repeated per-card GEM buffer allocations on i915 and Pi VC4.
        fn.glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(d->vertexScratch.size() * sizeof(GlVertex)),
                        d->vertexScratch.data(), GL_STREAM_DRAW);
    }

    fn.glEnable(GL_BLEND);
    fn.glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    bool clearedFaceDepth = false;
    for (const auto &span : spans) {
        if (!span.reflected && !clearedFaceDepth && d->hasDepthBuffer) {
            fn.glDepthMask(GL_TRUE);
            fn.glClear(GL_DEPTH_BUFFER_BIT);
            clearedFaceDepth = true;
        }
        if (span.useZ) {
            fn.glEnable(GL_DEPTH_TEST);
            fn.glDepthMask(GL_TRUE);
            fn.glDepthFunc(span.depthTest ? GL_LESS : GL_ALWAYS);
        } else {
            fn.glDisable(GL_DEPTH_TEST);
            fn.glDepthMask(GL_FALSE);
        }
        fn.glBindTexture(GL_TEXTURE_2D, span.texId);
        fn.glDrawArrays(GL_TRIANGLES, span.first, span.count);
        ++counters.draws;
    }

    fn.glDisable(GL_DEPTH_TEST);
    fn.glDepthMask(GL_TRUE);
    fn.glDisableVertexAttribArray(GLuint(d->locPos));
    fn.glDisableVertexAttribArray(GLuint(d->locRhw));
    fn.glDisableVertexAttribArray(GLuint(d->locUv));
    fn.glDisableVertexAttribArray(GLuint(d->locColor));
    fn.glBindBuffer(GL_ARRAY_BUFFER, 0);
    fn.glBindTexture(GL_TEXTURE_2D, 0);
    if (d->useVao) d->vao.release();
    d->program.release();
    if (d->frame == 1 && fn.glGetError() == GL_OUT_OF_MEMORY) {
        failure = "OpenGL out of memory on initial draw";
        return false;
    }
    return true;
}

} // namespace PiTunes
