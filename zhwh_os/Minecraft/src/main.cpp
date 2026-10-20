#include "minecraft/world.hpp"
#include "minecraft/mesh.hpp"
#include "GL/gl.h"
#include "graphics_trace.h"
extern "C" {
#include "../user/libuser.h"
}

int main() {
  minecraft::World world;
  const unsigned int capacity = 32768;
  minecraft::MeshVertex* meshStorage = (minecraft::MeshVertex*)sbrk(capacity * sizeof(minecraft::MeshVertex));
  GLVertex3D* vertices = (GLVertex3D*)sbrk(capacity * sizeof(GLVertex3D));
  if ((int)meshStorage < 0 || (int)vertices < 0) return -1;
  minecraft::Mesh mesh(meshStorage, capacity);
  if (minecraft::buildChunkMesh(world.starterChunk(), mesh) < 0) return -1;
  int count = 0;
  for (unsigned int i = 0; i < mesh.vertexCount && count < 32768; ++i) {
    const minecraft::MeshVertex& v = mesh.vertices[i];
    vertices[count++] = {v.x * 48 - 360, v.y * 48 - 120, v.z * 48 + 420,
                         v.color, v.u, v.v};
  }
  glClearColor(0.10f, 0.25f, 0.55f, 1.0f);
  glViewport(0, 0, 1024, 768);
  glEnable(GL_DEPTH_TEST);
  glMatrixMode(GL_PROJECTION); glLoadIdentity(); glPerspectiveFixed(420);
  glMatrixMode(GL_MODELVIEW); glLoadIdentity();
  int frame = 0;
  unsigned int fpsEpoch = time_seconds();
  int fpsFrames = 0;
  unsigned int clearCost=0, drawCost=0, presentCost=0, yieldCost=0;
  printf("[mc] demo started, vertices=%d\n", count);
  while (1) {
    unsigned int start = graphics_trace_clock();
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    unsigned int cleared = graphics_trace_clock();
    glPrepareFrame3D(frame >> 2);
    for (int offset = 0; offset < count; offset += GL_MAX_BATCH_VERTICES) {
      int batch = count - offset;
      if (batch > GL_MAX_BATCH_VERTICES) batch = GL_MAX_BATCH_VERTICES;
      glDrawTriangles3D(vertices + offset, batch);
    }
    unsigned int drawn = graphics_trace_clock();
    if (glPresent() != 0) return -1;
    unsigned int presented = graphics_trace_clock();
    yield();
    unsigned int finished = graphics_trace_clock();
    clearCost += cleared-start; drawCost += drawn-cleared;
    presentCost += presented-drawn; yieldCost += finished-presented;
    ++frame;
    ++fpsFrames;
    unsigned int now = time_seconds();
    if (now != fpsEpoch) {
      printf("[mc-perf] frames=%d elapsed_s=%u vertices=%d avg_kcycles clear=%u draw=%u present=%u yield=%u\n",
             fpsFrames, now-fpsEpoch, count, clearCost/fpsFrames,
             drawCost/fpsFrames, presentCost/fpsFrames, yieldCost/fpsFrames);
      fpsEpoch = now;
      fpsFrames = 0;
      clearCost=drawCost=presentCost=yieldCost=0;
    }
  }
  return 0;
}
