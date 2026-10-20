#include "minecraft/world.hpp"

namespace minecraft {
mc_size_t Chunk::index(int x, int y, int z) {
  if (x < 0 || x >= kChunkSize || y < 0 || y >= kChunkHeight || z < 0 || z >= kChunkSize) return 0;
  return (mc_size_t)((y * kChunkSize + z) * kChunkSize + x);
}

Chunk::Chunk() { for (mc_size_t i=0; i<kChunkSize*kChunkHeight*kChunkSize; ++i) blocks_[i]=Block::Air; }
Block Chunk::get(int x, int y, int z) const { return blocks_[index(x, y, z)]; }
void Chunk::set(int x, int y, int z, Block block) { blocks_[index(x, y, z)] = block; }

void Chunk::generateFlat(int groundHeight) {
  for (int y = 0; y < groundHeight && y < kChunkHeight; ++y)
    for (int z = 0; z < kChunkSize; ++z)
      for (int x = 0; x < kChunkSize; ++x)
        set(x, y, z, y == groundHeight - 1 ? Block::Grass : (y < 3 ? Block::Stone : Block::Dirt));
}

mc_size_t Chunk::solidBlockCount() const {
  mc_size_t count = 0;
  for (Block block : blocks_) if (block != Block::Air) ++count;
  return count;
}

World::World() { generateStarterArea(); }
void World::generateStarterArea() {
  /* Deterministic terrain keeps the user program freestanding while making
   * the renderer exercise occlusion and several block materials. */
  for (int z = 0; z < kChunkSize; ++z) {
    for (int x = 0; x < kChunkSize; ++x) {
      int h = 5 + ((x / 4 + z / 5 + ((x + z) % 5 == 0)) % 3);
      for (int y = 0; y < h; ++y)
        starter_.set(x, y, z, y == h - 1 ? Block::Grass : (y < 2 ? Block::Stone : Block::Dirt));
    }
  }
  /* Trees start at the actual terrain surface rather than a fixed height. */
  const int trees[3][2] = {{3, 4}, {11, 5}, {7, 12}};
  for (int t = 0; t < 3; ++t) {
    int x = trees[t][0], z = trees[t][1], ground = 0;
    for (int y = 0; y < kChunkHeight && starter_.get(x, y, z) != Block::Air; ++y)
      ground = y + 1;
    int trunkHeight = 3;
    for (int y = 0; y < trunkHeight; ++y)
      starter_.set(x, ground + y, z, Block::Wood);
    for (int dy = 1; dy <= 3; ++dy) {
      int radius = dy == 3 ? 1 : 2;
      for (int dz = -radius; dz <= radius; ++dz)
        for (int dx = -radius; dx <= radius; ++dx)
          if (dx * dx + dz * dz <= radius * radius + 1 &&
              starter_.get(x + dx, ground + trunkHeight - 1 + dy, z + dz) == Block::Air)
            starter_.set(x + dx, ground + trunkHeight - 1 + dy, z + dz, Block::Leaves);
    }
  }
}
}  // namespace minecraft
