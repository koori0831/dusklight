#ifndef J3DSHAPEDRAW_H
#define J3DSHAPEDRAW_H

#include <gx.h>
#include <types.h>

/**
 * @ingroup jsystem-j3d
 * 
 */
class J3DShapeDraw {
public:
    u32 countVertex(u32);
    void addTexMtxIndexInDL(u32, u32, u32);
    J3DShapeDraw(u8 const*, u32);
#if TARGET_PC
    J3DShapeDraw(u8 const*, u32, const GXVtxDescList*);
#endif
    void draw() const;

    virtual ~J3DShapeDraw();

    u8* getDisplayList() const { return (u8*)mDisplayList; }
    u32 getDisplayListSize() const { return mDisplayListSize; }
#if TARGET_VITA
    /** Whether the arrays that the next draws read stay as they are for as long as the model exists. */
    static bool sKeepsVertices;

    void setDisplayListSize(u32 size);
#else
    void setDisplayListSize(u32 size) { mDisplayListSize = size; }
#endif

private:
    /* 0x04 */ u32 mDisplayListSize;
    /* 0x08 */ void* mDisplayList;
#if TARGET_VITA
    u32 mNumber;  // of the content, see vita/shape_list.hpp
#endif
};

#endif /* J3DSHAPEDRAW_H */
