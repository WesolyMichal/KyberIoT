#include "k_pke.h"
#include "ml_kem_internal.h"

void KeyGen_internal(MLKEM_512_ctx* ctx, uint8_t* rand_d, uint8_t* rand_z){
    KPKE_KeyGen(&ctx->SHA_ctx,
                ctx->WorkingPolynomials,
                rand_d,
                ctx->dec_key.pola.encrypt.bajty,
                ctx->dec_key.pola.decrypt);
    
    Kyber_H(&ctx->SHA_ctx, ctx->dec_key.pola.H_encrypt.bytes, ctx->dec_key.pola.encrypt.bajty, 384*2+32);
    
    for(uint8_t i = 0; i<32; i++){
        ctx->dec_key.pola.rand_z.bytes[i] = rand_z[i];
    }    
}

void Encaps_internal(MLKEM_512_ctx* ctx, uint8_t* rand_m){
    Kyber_H(&ctx->SHA_ctx, ctx->working32.bytes, ctx->enc_key.bajty, 384*2+32);
    
    //KyberG
    SHAKE128_Init(&ctx->SHA_ctx, 72, 0x06);
    SHAKE128_Absorb(&ctx->SHA_ctx, rand_m, 32);
    SHAKE128_Absorb(&ctx->SHA_ctx, ctx->working32.bytes, 32);
    SHAKE128_PadAbsorb(&ctx->SHA_ctx);
    SHAKE128_Squeeze(&ctx->SHA_ctx, ctx->ss_key.bytes, 32);
    SHAKE128_Squeeze(&ctx->SHA_ctx, ctx->working32.bytes, 32);
    
    KPKE_Encrypt(&ctx->SHA_ctx,
                 ctx->WorkingPolynomials,
                 ctx->enc_key.bajty,
                 rand_m,
                 ctx->working32.bytes,
                 ctx->ciphertext);
}

uint8_t Decaps_internal(MLKEM_512_ctx* ctx){
    KPKE_Decrypt(ctx->dec_key.pola.decrypt,
                 ctx->ciphertext,
                 ctx->message.bytes,
                 ctx->WorkingPolynomials);
    
    //KyberG
    SHAKE128_Init(&ctx->SHA_ctx, 72, 0x06);
    SHAKE128_Absorb(&ctx->SHA_ctx, ctx->message.bytes, 32);
    SHAKE128_Absorb(&ctx->SHA_ctx, ctx->dec_key.pola.H_encrypt.bytes, 32);
    SHAKE128_PadAbsorb(&ctx->SHA_ctx);
    SHAKE128_Squeeze(&ctx->SHA_ctx, ctx->ss_key.bytes, 32);
    SHAKE128_Squeeze(&ctx->SHA_ctx, ctx->working32.bytes, 32);
    
    uint8_t result = KPKE_Encrypt_Verify(&ctx->SHA_ctx,
                                         ctx->WorkingPolynomials,
                                         ctx->dec_key.pola.encrypt.bajty,
                                         ctx->message.bytes,
                                         ctx->working32.bytes,
                                         ctx->ciphertext);
    
    SHAKE128_Init(&ctx->SHA_ctx, 136, 0x1F);
    SHAKE128_Absorb(&ctx->SHA_ctx, ctx->dec_key.pola.rand_z.bytes, 32);
    SHAKE128_Absorb(&ctx->SHA_ctx, ctx->ciphertext, 32*(10*2+4));
    SHAKE128_PadAbsorb(&ctx->SHA_ctx);
    SHAKE128_Squeeze(&ctx->SHA_ctx, ctx->working32.bytes, 32);
    
    uint32_t nz = result;
    nz = (nz | -nz) >> 31;
    uint8_t mask = (uint8_t)(0-nz);
    
    for(uint8_t i = 0; i<32; i++){
        ctx->ss_key.bytes[i] ^= mask & (ctx->ss_key.bytes[i] ^ ctx->working32.bytes[i]);
    }
    
    return result;
}