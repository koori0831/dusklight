#pragma once

class J3DVertexBuffer;
class J3DDeformData;

namespace dusk::interp::vertex {

#if TARGET_VITA
// See frame_interpolation.h
inline void capture(J3DVertexBuffer*, const J3DDeformData*) {}
inline void* positions(const J3DVertexBuffer*, void* current) { return current; }
inline void* normals(const J3DVertexBuffer*, void* current) { return current; }
inline void reset(const J3DVertexBuffer*) {}
inline void invalidate(const J3DDeformData*) {}
#else
void capture(J3DVertexBuffer* buffer, const J3DDeformData* deformation);
void* positions(const J3DVertexBuffer* buffer, void* current);
void* normals(const J3DVertexBuffer* buffer, void* current);
void reset(const J3DVertexBuffer* buffer);
void invalidate(const J3DDeformData* deformation);
void prune();
void clear();
#endif

}  // namespace dusk::interp::vertex
