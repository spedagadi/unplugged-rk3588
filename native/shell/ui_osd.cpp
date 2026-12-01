#include "ui_osd.h"

#include <cairo/cairo.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";
const char *kFs =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform sampler2D uT; uniform float uAlpha; in vec2 v_uv; out vec4 frag;\n"
    // Premultiplied: scale every channel, so a faded toast does not turn into
    // a grey plate.
    "void main(){ frag = texture(uT, v_uv) * uAlpha; }\n";

GLuint compile(GLenum t, const char *s) {
    GLuint id = glCreateShader(t);
    glShaderSource(id, 1, &s, nullptr);
    glCompileShader(id);
    return id;
}

void read_file(const char *p, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(p, "rb");
    if (!f) return;
    size_t got = fread(out, 1, n - 1, f);
    out[got] = 0;
    fclose(f);
    for (size_t i = 0; i < got; i++)
        if (out[i] == '\n' || out[i] == '\r' || out[i] == 0) {
            out[i] = 0;
            break;
        }
}

int find_zone(const char *want) {
    for (int i = 0; i < 16; i++) {
        char p[96], t[64];
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", i);
        read_file(p, t, sizeof t);
        if (t[0] && strcmp(t, want) == 0) return i;
    }
    return -1;
}

double zone_temp(int z) {
    if (z < 0) return -1.0;
    char p[96];
    snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", z);
    FILE *f = fopen(p, "r");
    if (!f) return -1.0;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v > 0 ? v / 1000.0 : -1.0;
}

void gpu_stats(int *pct, long long *hz) {
    char b[64];
    *pct = 0;
    *hz = 0;
    read_file("/sys/class/devfreq/fb000000.gpu/load", b, sizeof b);
    const char *at = strchr(b, '@');
    if (at) {
        *pct = atoi(b);
        *hz = atoll(at + 1);
    }
}

long long cpu_freq_max() {
    long long best = 0;
    for (int i = 0; i < 8; i++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", i);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        long long v = 0;
        if (fscanf(f, "%lld", &v) == 1 && v > best) best = v;
        fclose(f);
    }
    return best;
}

void text(cairo_t *cr, double x, double y, double px, int bold, double r,
          double g, double b, const char *s) {
    cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD
                                : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, px);
    cairo_set_source_rgba(cr, r, g, b, 1.0);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, s);
}

}  // namespace

// CPU utilisation from /proc/stat deltas. Called once a second by the facts
// thread (never the frame loop); the first call only seeds the previous
// counters, so the value appears from the second poll on.
static void cpu_load(int *pct) {
    static long long prevIdle = -1, prevTotal = -1;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[256];
    const bool got = fgets(line, sizeof line, f) != nullptr;
    fclose(f);
    if (!got) return;
    long long v[10] = {0};
    const int n = sscanf(line,
                         "cpu %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld",
                         &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                         &v[7], &v[8], &v[9]);
    if (n < 4) return;
    const long long idle = v[3] + v[4];   // idle + iowait
    long long total = 0;
    for (int i = 0; i < n && i < 10; i++) total += v[i];
    if (prevTotal >= 0 && total > prevTotal) {
        const double dt = (double)(total - prevTotal);
        const double di = (double)(idle - prevIdle);
        int p = (int)(100.0 * (dt - di) / dt + 0.5);
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        if (pct) *pct = p;
    }
    prevTotal = total;
    prevIdle = idle;
}

void hardware_stats(HwStats *out) {
    if (!out) return;
    gpu_stats(&out->gpuPct, &out->gpuHz);
    out->gpuTempC = zone_temp(find_zone("gpu-thermal"));
    out->cpuTempC = zone_temp(find_zone("soc-thermal"));
    out->cpuHz = cpu_freq_max();
    cpu_load(&out->cpuPct);
}

bool InfoPanel::init(int panelW, int panelH) {
    panelW_ = panelW;
    panelH_ = panelH;
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, kFs));
    glLinkProgram(prog_);
    t_ = glGetUniformLocation(prog_, "uT");
    glUseProgram(prog_);
    glUniform1i(t_, 0);
    glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    rgba_ = new unsigned char[(size_t)w_ * h_ * 4];
    surf_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w_, h_);
    cr_ = cairo_create((cairo_surface_t *)surf_);

    glGenBuffers(1, &vbo_);
    const float m = 24.0f;
    const float x0 = -1.0f + 2.0f * m / panelW_;
    const float x1 = -1.0f + 2.0f * (m + w_) / panelW_;
    const float yTop = 1.0f - 2.0f * m / panelH_;
    const float yBot = 1.0f - 2.0f * (m + h_) / panelH_;
    const float q[] = {x0, yBot, 0, 1, x1, yBot, 1, 1, x1, yTop, 1, 0,
                       x0, yBot, 0, 1, x1, yTop, 1, 0, x0, yTop, 0, 0};
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW);
    return true;
}

void InfoPanel::draw(const OsdData &d) {
    cairo_t *cr = (cairo_t *)cr_;
    cairo_surface_t *surf = (cairo_surface_t *)surf_;
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    const double rad = 16.0;
    cairo_new_path(cr);
    cairo_arc(cr, rad, rad, rad, 3.14159265, 4.71238898);
    cairo_arc(cr, w_ - rad, rad, rad, 4.71238898, 6.28318531);
    cairo_arc(cr, w_ - rad, h_ - rad, rad, 0.0, 1.57079633);
    cairo_arc(cr, rad, h_ - rad, rad, 1.57079633, 3.14159265);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.86);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1.0, 0.50, 0.12, 0.60);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    const double OR = 1.0, OG = 0.50, OB = 0.12;
    char b[256];
    text(cr, 24, 42, 25, 1, OR, OG, OB, "UNPLUGGED");
    text(cr, 218, 42, 18, 0, 0.55, 0.55, 0.56, "ZION PIPELINE · LIVE");

    double y = 78;
    auto row = [&](const char *label, const char *fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(b, sizeof b, fmt, ap);
        va_end(ap);
        if (label[0]) text(cr, 24, y, 17, 1, OR, OG, OB, label);
        text(cr, 170, y, 17, 0, 0.93, 0.91, 0.88, b);
        y += 23;
    };

    int gp = 0;
    long long ghz = 0;
    gpu_stats(&gp, &ghz);
    const double gt = zone_temp(find_zone("gpu-thermal"));
    const double st = zone_temp(find_zone("soc-thermal"));
    const long long chz = cpu_freq_max();

    row("MODE", "%s", d.mode);
    row("OUTPUT", "%dx%d", d.panelW, d.panelH);
    if (d.vp)
        row("INPUT", "%dx%d · %s", d.input.width, d.input.height,
            pixel_format_name(d.input.format));
    else
        row("INPUT", "%s", d.file ? d.file : "player");
    row("FRAME", "%.2f fps · %lld frames%s", d.fps, d.frames,
        d.drops >= 0 ? "" : "");
    if (d.drops >= 0) row("DROPS", "%lld", d.drops);
    row("NLS", "%s · ratio %.2f/%.2f · active %.3f..%.3f", d.nlsOn ? "ON" : "OFF",
        d.nlsRatio[0], d.nlsRatio[1], d.active[1], d.active[3]);
    text(cr, 24, y, 17, 1, OR, OG, OB, "GPU");
    snprintf(b, sizeof b, "Mali-G610 · %.1f°C · %d%% · %lld MHz", gt, gp,
             ghz / 1000000);
    text(cr, 170, y, 17, 0, 0.93, 0.91, 0.88, b);
    y += 23;
    text(cr, 24, y, 17, 1, OR, OG, OB, "CPU");
    snprintf(b, sizeof b, "RK3588 · %.1f°C · %lld MHz", st, chz / 1000);
    text(cr, 170, y, 17, 0, 0.93, 0.91, 0.88, b);
    y += 23;
    text(cr, 24, y, 15, 0, 0.55, 0.55, 0.56,
         "m = VP/Player · i = panel · q = quit");

    // Right column: the values the phone just changed.
    if (d.kvCount > 0) {
        const double kx = 560, ky0 = 78;
        text(cr, kx, 42, 16, 1, OR, OG, OB, "PICTURE · WEB");
        double ky = ky0;
        for (int i = 0; i < d.kvCount && i < 10; i++) {
            const char *lab = d.kvLabel[i] ? d.kvLabel[i] : "";
            const char *val = d.kvValue[i] ? d.kvValue[i] : "";
            char tmp[64];
            snprintf(tmp, sizeof tmp, "%s", lab);
            text(cr, kx, ky, 15, 0, 0.72, 0.75, 0.78, tmp);
            snprintf(tmp, sizeof tmp, "%s", val);
            text(cr, kx + 250, ky, 16, 1, 0.36, 0.78, 0.98, tmp);
            ky += 22;
        }
    }

    cairo_surface_flush(surf);
    const unsigned char *src = cairo_image_surface_get_data(surf);
    const int stride = cairo_image_surface_get_stride(surf);
    unsigned char *o = rgba_;
    for (int yy = 0; yy < h_; yy++) {
        const unsigned char *s = src + (size_t)yy * stride;
        for (int xx = 0; xx < w_; xx++, o += 4) {
            o[0] = s[xx * 4 + 2];
            o[1] = s[xx * 4 + 1];
            o[2] = s[xx * 4 + 0];
            o[3] = s[xx * 4 + 3];
        }
    }
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba_);

    glViewport(0, 0, panelW_, panelH_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(prog_);
    glUniform1f(glGetUniformLocation(prog_, "uAlpha"), 1.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_);
    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
}

// Bottom-centre pill: the Windows toast, in the overlay's own scale. Drawn in
// its own surface so it does not have to live inside the info card.
void InfoPanel::toast(const char *text, double alpha) {
    if (!text || !*text || alpha <= 0.01) return;
    const bool changed = strcmp(text, toastText_) != 0;
    snprintf(toastText_, sizeof toastText_, "%s", text);

    // 26px text at 1080p, scaled for the panel: 36px on a 1440p screen reads
    // from a sofa, 26px does not.
    const double scale = panelH_ >= 2000 ? 1.8 : (panelH_ >= 1200 ? 1.4 : 1.0);
    const int px = (int)(26 * scale);
    const int padX = (int)(28 * scale), padY = (int)(18 * scale);
    const int h = (int)(36 * scale) + 2 * padY;

    // Measure once per text change.
    int tw = 0;
    if (changed || !toastSurf_) {
        cairo_surface_t *probe =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
        cairo_t *cr = cairo_create(probe);
        cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, px);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, toastText_, &ext);
        tw = (int)ext.x_advance;
        cairo_destroy(cr);
        cairo_surface_destroy(probe);
        toastW_ = tw + 2 * padX;
        toastH_ = h;
        if (toastSurf_) {
            cairo_destroy((cairo_t *)toastCr_);
            cairo_surface_destroy((cairo_surface_t *)toastSurf_);
            delete[] toastRgba_;
        }
        toastSurf_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, toastW_,
                                                toastH_);
        toastCr_ = cairo_create((cairo_surface_t *)toastSurf_);
        toastRgba_ = new unsigned char[(size_t)toastW_ * toastH_ * 4];

        cairo_t *t = (cairo_t *)toastCr_;
        cairo_surface_t *s = (cairo_surface_t *)toastSurf_;
        cairo_set_operator(t, CAIRO_OPERATOR_CLEAR);
        cairo_paint(t);
        cairo_set_operator(t, CAIRO_OPERATOR_OVER);
        const double r = 8.0 * scale;
        cairo_new_path(t);
        cairo_arc(t, r, r, r, 3.14159265, 4.71238898);
        cairo_arc(t, toastW_ - r, r, r, 4.71238898, 6.28318531);
        cairo_arc(t, toastW_ - r, toastH_ - r, r, 0.0, 1.57079633);
        cairo_arc(t, r, toastH_ - r, r, 1.57079633, 3.14159265);
        cairo_close_path(t);
        cairo_set_source_rgba(t, 0.055, 0.055, 0.063, 0.94);
        cairo_fill_preserve(t);
        cairo_set_source_rgba(t, 0.55, 0.55, 0.58, 0.75);
        cairo_set_line_width(t, 1.5 * scale);
        cairo_stroke(t);
        cairo_select_font_face(t, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(t, px);
        cairo_set_source_rgba(t, 1.0, 0.54, 0.30, 1.0);   // ACCENT2
        cairo_move_to(t, padX, padY + px * 0.82);
        cairo_show_text(t, toastText_);
        cairo_surface_flush(s);
    }

    // Upload (alpha is baked into the draw, so the text is re-uploaded only
    // when it changes; the fade is a uniform below).
    const cairo_surface_t *s = (const cairo_surface_t *)toastSurf_;
    const unsigned char *src = cairo_image_surface_get_data(
        const_cast<cairo_surface_t *>(s));
    const int stride = cairo_image_surface_get_stride(
        const_cast<cairo_surface_t *>(s));
    unsigned char *o = toastRgba_;
    for (int y = 0; y < toastH_; y++) {
        const unsigned char *row = src + (size_t)y * stride;
        for (int x = 0; x < toastW_; x++, o += 4) {
            o[0] = row[x * 4 + 2];
            o[1] = row[x * 4 + 1];
            o[2] = row[x * 4 + 0];
            o[3] = row[x * 4 + 3];
        }
    }
    if (!toastTex_) glGenTextures(1, &toastTex_);
    glBindTexture(GL_TEXTURE_2D, toastTex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, toastW_, toastH_, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, toastRgba_);

    if (!toastVbo_) glGenBuffers(1, &toastVbo_);
    const float margin = 80.0f * (float)scale;      // above the bottom edge
    const float x0 = -2.0f * (toastW_ / 2.0f) / panelW_;
    const float x1 = 2.0f * (toastW_ / 2.0f) / panelW_;
    const float y1 = -1.0f + 2.0f * margin / panelH_;
    const float y0 = y1 - 2.0f * toastH_ / panelH_;
    const float q[] = {x0, y0, 0, 1, x1, y0, 1, 1, x1, y1, 1, 0,
                       x0, y0, 0, 1, x1, y1, 1, 0, x0, y1, 0, 0};
    glBindBuffer(GL_ARRAY_BUFFER, toastVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_DYNAMIC_DRAW);

    glViewport(0, 0, panelW_, panelH_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(prog_);
    glUniform1f(glGetUniformLocation(prog_, "uAlpha"), (GLfloat)alpha);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, toastTex_);
    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, toastVbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
}

void InfoPanel::shutdown() {
    if (toastCr_) cairo_destroy((cairo_t *)toastCr_);
    if (toastSurf_) cairo_surface_destroy((cairo_surface_t *)toastSurf_);
    if (toastRgba_) delete[] toastRgba_;
    if (toastTex_) glDeleteTextures(1, &toastTex_);
    if (toastVbo_) glDeleteBuffers(1, &toastVbo_);
    toastCr_ = toastSurf_ = toastRgba_ = nullptr;
    toastTex_ = toastVbo_ = 0;
    if (cr_) cairo_destroy((cairo_t *)cr_);
    if (surf_) cairo_surface_destroy((cairo_surface_t *)surf_);
    delete[] rgba_;
    rgba_ = nullptr;
    if (tex_) glDeleteTextures(1, &tex_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (prog_) glDeleteProgram(prog_);
}

}  // namespace uq