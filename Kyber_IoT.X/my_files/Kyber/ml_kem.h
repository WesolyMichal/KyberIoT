#ifndef ML_KEM
#define ML_KEM

#include "ml_kem_internal.h"

void SetEncKey(MLKEM_512_ctx* ctx, uint8_t* enc_key, uint16_t byte_count, uint16_t offset);
void GetEncKey(MLKEM_512_ctx* ctx, uint8_t* enc_key_out, uint16_t byte_count, uint16_t offset);

void SetCipherText(MLKEM_512_ctx* ctx, uint8_t* ciphertext_in, uint16_t byte_count, uint16_t offset);
void GetCipherText(MLKEM_512_ctx* ctx, uint8_t* ciphertext_out, uint16_t byte_count, uint16_t offset);

void GetSharedKey(MLKEM_512_ctx* ctx, uint8_t* key_out, uint16_t byte_count, uint16_t offset);

uint8_t MLKEM_KeyGen(MLKEM_512_ctx* ctx, uint8_t* rand_d, uint8_t* rand_z);
uint8_t MLKEM_Encaps(MLKEM_512_ctx* ctx, uint8_t* rand_m);
uint8_t MLKEM_Decaps(MLKEM_512_ctx* ctx);

#endif
