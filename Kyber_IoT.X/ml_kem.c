#include "k_pke.h"
#include "ml_kem.h"

void KeyGen_internal(MLKEM_512_ctx* ctx, uint8_t* rand_d, uint8_t* rand_z){
    KPKE_KeyGen(&ctx->SHA_ctx,
                &ctx->WorkingPolynomials,
                rand_d,
                &ctx->enc_key.bajty,
                &ctx->dec_key.bajty);
    
    
}
