#ifndef KyberTests
#define KyberTests

#include <stdint.h>
#include "ml_kem.h"

uint8_t Test_ByteEncDec(char* result);
uint8_t Test_PolyInv(char* result);
uint8_t Test_SimplePolyMul(uint8_t power, char* result);
void Test_KeyGen(MLKEM_512_ctx* ctx, uint8_t vector_num);
uint8_t Test_EncapsDecaps(MLKEM_512_ctx* ctx, uint8_t vector_num, char* result);

#endif
