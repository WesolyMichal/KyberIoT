#include "ml_kem.h"

void SetEncKey(MLKEM_512_ctx* ctx, uint8_t* enc_key, uint16_t byte_count, uint16_t offset){
    for(uint16_t i = 0; i<byte_count; i++){
        ctx->enc_key.bajty[i+offset] = enc_key[i];
    }
}

void GetEncKey(MLKEM_512_ctx* ctx, uint8_t* enc_key_out, uint16_t byte_count, uint16_t offset){
    for(uint16_t i = 0; i<byte_count; i++){
        enc_key_out[i] = ctx->dec_key.pola.encrypt.bajty[i+offset];
    }
}

void SetCipherText(MLKEM_512_ctx* ctx, uint8_t* ciphertext_in, uint16_t byte_count, uint16_t offset){
    for(uint16_t i = 0; i<byte_count; i++){
        ctx->ciphertext[i+offset] = ciphertext_in[i];
    }
}

void GetCipherText(MLKEM_512_ctx* ctx, uint8_t* ciphertext_out, uint16_t byte_count, uint16_t offset){
    for(uint16_t i = 0; i<byte_count; i++){
        ciphertext_out[i] = ctx->ciphertext[i+offset];
    }
}

void GetSharedKey(MLKEM_512_ctx* ctx, uint8_t* key_out, uint16_t byte_count, uint16_t offset){
    for(uint16_t i = 0; i<byte_count; i++){
        key_out[i] = ctx->ss_key.bytes[i+offset];
    }
}

uint8_t MLKEM_KeyGen(MLKEM_512_ctx* ctx, uint8_t* rand_d, uint8_t* rand_z){
    uint8_t invalid = 0b11;
    
    for(uint8_t i = 0; i<32; i++){
        if(rand_d[i] != 0) invalid &= ~(1<<0);
        if(rand_z[i] != 0) invalid &= ~(1<<1);
    }    
    
    if(invalid != 0) return 0;
    
    KeyGen_internal(ctx, rand_d, rand_z);
    
    return 1;
}

uint8_t MLKEM_Encaps(MLKEM_512_ctx* ctx, uint8_t* rand_m){
    uint8_t invalid = 1;
    
    for(uint8_t i = 0; i<32; i++){
        if(rand_m[i] != 0){
            invalid = 0;
            break;
        }
    }
    if(invalid != 0) return 0;
    
    Encaps_internal(ctx, rand_m);
    return 1;
}

uint8_t MLKEM_Decaps(MLKEM_512_ctx* ctx){
    uint8_t result = Decaps_internal(ctx);
    return result;
}