#ifndef HILLSON_GL_H
#define HILLSON_GL_H

#include <stdint.h>
#define glClearColor tgl_glClearColor
#define glClear tgl_glClear
#define glEnable tgl_glEnable
#define glViewport tgl_glViewport
#define glMatrixMode tgl_glMatrixMode
#define glLoadIdentity tgl_glLoadIdentity
#define glPushMatrix tgl_glPushMatrix
#define glPopMatrix tgl_glPopMatrix
#define glTranslatef tgl_glTranslatef
#define glRotatef tgl_glRotatef
#define glFrustum tgl_glFrustum
#define glBegin tgl_glBegin
#define glEnd tgl_glEnd
#define glColor4f tgl_glColor4f
#define glTexCoord2f tgl_glTexCoord2f
#define glVertex3f tgl_glVertex3f
#define glGenTextures tgl_glGenTextures
#define glBindTexture tgl_glBindTexture
#define glTexImage2D tgl_glTexImage2D
#include "../../src/tinygl/gl_vendor.h"
#undef glClearColor
#undef glClear
#undef glEnable
#undef glViewport
#undef glMatrixMode
#undef glLoadIdentity
#undef glPushMatrix
#undef glPopMatrix
#undef glTranslatef
#undef glRotatef
#undef glFrustum
#undef glBegin
#undef glEnd
#undef glColor4f
#undef glTexCoord2f
#undef glVertex3f
#undef glGenTextures
#undef glBindTexture
#undef glTexImage2D
#ifdef __cplusplus
extern "C" {
#endif

#define GL_MAX_BATCH_VERTICES 256

void glClearColor(GLfloat,GLfloat,GLfloat,GLfloat);
void glClear(GLenum);
void glEnable(GLenum);
void glViewport(int,int,int,int);
void glMatrixMode(GLenum);
void glLoadIdentity(void);
void glPushMatrix(void);
void glPopMatrix(void);
void glTranslatef(float,float,float);
void glRotatef(float,float,float,float);
void glFrustum(double,double,double,double,double,double);
void glBegin(int);
void glEnd(void);
void glColor4f(float,float,float,float);
void glTexCoord2f(float,float);
void glVertex3f(float,float,float);
void glGenTextures(int,unsigned int*);
void glBindTexture(int,int);

typedef struct { int x,y; uint32_t color; int u,v; uint32_t depth; int uq,vq,q; } GLVertex2D;
typedef struct { int x,y,z; uint32_t color; int u,v; } GLVertex3D;
typedef struct { int32_t m[16]; } GLMatrix4;

void glDrawArrays(GLenum,int,GLsizei);
void glVertexData2D(const GLVertex2D*,GLsizei);
void glTexImage2D(GLsizei,GLsizei,const uint32_t*);
void glDrawTriangles3D(const GLVertex3D*,GLsizei);
void glPrepareFrame3D(int rotation_step);
void glSetRotationStep(int);
void glTranslateFixed(int,int,int);
void glRotateYStep(int);
void glPerspectiveFixed(int);
int glPresent(void);

#ifdef __cplusplus
}
#endif
#endif
