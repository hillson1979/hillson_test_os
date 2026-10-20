#include "GL/gl.h"
#include "graph_user.h"
#include "tinygl/zbuffer.h"

static graph_display_info_t display;
static ZBuffer *zbuffer;
static int initialized;
static int rotation_step;
static unsigned int bound_texture;
static const GLVertex2D *vertex_data;
static GLsizei vertex_count;
#define GL_RENDER_SCALE 2
static uint32_t *scaled_frame;
static uint32_t render_width, render_height;
static int ensure_init(void);

#define FORWARD0(name) void name(void) { if (ensure_init() == 0) tgl_##name(); }

void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { if (ensure_init() == 0) tgl_glClearColor(r,g,b,a); }
void glClear(GLenum mask) { if (ensure_init() == 0) tgl_glClear((int)mask); }
void glEnable(GLenum cap) { if (ensure_init() == 0) tgl_glEnable((int)cap); }
void glViewport(int x,int y,int w,int h) { if (ensure_init() == 0) tgl_glViewport(x / GL_RENDER_SCALE, y / GL_RENDER_SCALE, w / GL_RENDER_SCALE, h / GL_RENDER_SCALE); }
void glMatrixMode(GLenum mode) { if (ensure_init() == 0) tgl_glMatrixMode((int)mode); }
FORWARD0(glLoadIdentity)
FORWARD0(glPushMatrix)
FORWARD0(glPopMatrix)
void glTranslatef(float x,float y,float z) { if (ensure_init() == 0) tgl_glTranslatef(x,y,z); }
void glRotatef(float a,float x,float y,float z) { if (ensure_init() == 0) tgl_glRotatef(a,x,y,z); }
void glFrustum(double l,double r,double b,double t,double n,double f) { if (ensure_init() == 0) tgl_glFrustum(l,r,b,t,n,f); }
void glBegin(int mode) { if (ensure_init() == 0) tgl_glBegin(mode); }
FORWARD0(glEnd)
void glColor4f(float r,float g,float b,float a) { if (ensure_init() == 0) tgl_glColor4f(r,g,b,a); }
void glTexCoord2f(float s,float t) { if (ensure_init() == 0) tgl_glTexCoord2f(s,t); }
void glVertex3f(float x,float y,float z) { if (ensure_init() == 0) tgl_glVertex3f(x,y,z); }
void glGenTextures(int n,unsigned int *textures) { if (ensure_init() == 0) tgl_glGenTextures(n,textures); }
void glBindTexture(int target,int texture) { if (ensure_init() == 0) tgl_glBindTexture(target,texture); }
#undef FORWARD0

static int ensure_init(void) {
    if (initialized) return 0;
    if (graph_get_display_info(&display) != 0 || !display.width || !display.height ||
        display.width > 1024 || display.height > 768) return -1;
    render_width = display.width / GL_RENDER_SCALE;
    render_height = display.height / GL_RENDER_SCALE;
    zbuffer = ZB_open((int)render_width, (int)render_height, ZB_MODE_RGBA,
                      0, 0, 0, 0);
    if (!zbuffer) return -1;
    scaled_frame = (uint32_t *)gl_malloc((int)(display.width * display.height * sizeof(uint32_t)));
    if (!scaled_frame) return -1;
    glInit(zbuffer);
    initialized = 1;
    return 0;
}

void glTexImage2D(GLsizei width, GLsizei height, const uint32_t *pixels) {
    unsigned char *rgb;
    unsigned int i, n;
    if (ensure_init() != 0 || width <= 0 || height <= 0 || !pixels) return;
    n = (unsigned int)width * (unsigned int)height;
    rgb = (unsigned char *)gl_malloc((int)(n * 3u));
    if (!rgb) return;
    for (i = 0; i < n; ++i) {
        rgb[i * 3u] = (unsigned char)(pixels[i] >> 16);
        rgb[i * 3u + 1] = (unsigned char)(pixels[i] >> 8);
        rgb[i * 3u + 2] = (unsigned char)pixels[i];
    }
    if (!bound_texture) {
        glGenTextures(1, &bound_texture);
        glBindTexture(GL_TEXTURE_2D, (int)bound_texture);
    }
    tgl_glTexImage2D(GL_TEXTURE_2D, 0, 3, width, height, 0,
                     GL_RGB, GL_UNSIGNED_BYTE, rgb);
}

void glVertexData2D(const GLVertex2D *vertices, GLsizei count) {
    vertex_data = vertices;
    vertex_count = count;
}

void glDrawArrays(GLenum mode, int first, GLsizei count) {
    int i;
    if (ensure_init() != 0 || mode != GL_TRIANGLES || !vertex_data ||
        first < 0 || count < 3 || first + count > vertex_count) return;
    glBegin(GL_TRIANGLES);
    for (i = first; i + 2 < first + count; i += 3) {
        int j;
        for (j = 0; j < 3; ++j) {
            const GLVertex2D *v = &vertex_data[i + j];
            float r = (float)((v->color >> 16) & 255u) / 255.0f;
            float g = (float)((v->color >> 8) & 255u) / 255.0f;
            float b = (float)(v->color & 255u) / 255.0f;
            glColor4f(r, g, b, 1.0f);
            glTexCoord2f((float)v->u / 65536.0f, (float)v->v / 65536.0f);
            glVertex3f((float)v->x, (float)v->y, 0.0f);
        }
    }
    glEnd();
}

void glDrawTriangles3D(const GLVertex3D *vertices, GLsizei count) {
    int i;
    if (ensure_init() != 0 || !vertices || count < 3 ||
        count > GL_MAX_BATCH_VERTICES) return;
    glBegin(GL_TRIANGLES);
    for (i = 0; i + 2 < count; ++i) {
        const GLVertex3D *v = &vertices[i];
        float r = (float)((v->color >> 16) & 255u) / 255.0f;
        float g = (float)((v->color >> 8) & 255u) / 255.0f;
        float b = (float)(v->color & 255u) / 255.0f;
        glColor4f(r, g, b, 1.0f);
        glTexCoord2f((float)v->u / 65536.0f, (float)v->v / 65536.0f);
        glVertex3f((float)v->x, (float)v->y, (float)-v->z);
    }
    glEnd();
}

void glPrepareFrame3D(int step) {
    if (ensure_init() != 0) return;
    rotation_step = step & 7;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -512.0f);
    glRotatef((float)(rotation_step * 45), 0.0f, 1.0f, 0.0f);
}

void glSetRotationStep(int step) { rotation_step = step & 7; }
void glTranslateFixed(int x, int y, int z) {
    glTranslatef((float)x / 256.0f, (float)y / 256.0f, (float)z / 256.0f);
}
void glRotateYStep(int step) { glRotatef((float)((step & 7) * 45), 0.0f, 1.0f, 0.0f); }

void glPerspectiveFixed(int focal_length) {
    double half_width, half_height;
    if (ensure_init() != 0 || focal_length <= 0) return;
    half_width = (double)render_width / (2.0 * (double)focal_length);
    half_height = (double)render_height / (2.0 * (double)focal_length);
    glFrustum(-half_width, half_width, -half_height, half_height, 1.0, 8192.0);
}

int glPresent(void) {
    uint32_t x, y;
    const uint32_t *src;
    if (ensure_init() != 0) return -1;
    src = (const uint32_t *)zbuffer->pbuf;
    for (y = 0; y < display.height; ++y) {
        uint32_t sy = y / GL_RENDER_SCALE;
        for (x = 0; x < display.width; ++x)
            scaled_frame[y * display.width + x] = src[sy * render_width + x / GL_RENDER_SCALE];
    }
    return graph_present_frame(scaled_frame, display.width, display.height,
                               display.width * (uint32_t)sizeof(uint32_t));
}
