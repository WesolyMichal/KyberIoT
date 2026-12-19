#include "ml_kem_const.h"

inline int32_t modQ(int32_t a){
    const int32_t v = 20159;
    
    int32_t t = ((int64_t)v * a + (1LL << 25) ) >> 26;
    int32_t r = a-t*KyberQ;
    r += (r>>31) & KyberQ;
    return r;
};
