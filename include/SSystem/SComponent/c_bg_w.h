#ifndef C_BG_W_H
#define C_BG_W_H

#include <types.h>

class cBgW_BgId {
private:
    /* 0x0 */ u16 m_id;
    /* 0x4 vtable */

public:
    void Release();
    bool ChkUsed() const;
    void Regist(int);

    virtual ~cBgW_BgId() {}

    cBgW_BgId() { Ct(); }
    void Ct() { m_id = 0x100; }

    int GetId() const { return m_id; }
};

#if TARGET_VITA
inline bool cBgW_CheckBGround(float y) { return y >= 0.5f; }
inline bool cBgW_CheckBRoof(float y) { return y < (-4.0f / 5.0f); }
inline bool cBgW_CheckBWall(float y) { return !cBgW_CheckBGround(y) && !cBgW_CheckBRoof(y); }
#else
bool cBgW_CheckBGround(float a1);
bool cBgW_CheckBRoof(float a1);
bool cBgW_CheckBWall(float a1);
#endif

#endif /* C_BG_W_H */
