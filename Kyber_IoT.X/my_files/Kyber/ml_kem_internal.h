/* 
 * File:   ml_kem.h
 * Author: mwes
 *
 * Created on December 8, 2026, 4:53 PM
 */

#ifndef ML_KEM_H
#define	ML_KEM_H

#ifdef	__cplusplus
extern "C" {
#endif

#include "ml_kem_const.h"
#include "SHA3.h"
    
typedef struct {
    uint8_t bytes[32];
} t_32B;

typedef struct {
    uint8_t bajty[384*2+32];
} enc_key_512_t;    
    
#define s_enc_key enc_key_512_t

typedef struct {
    uint8_t decrypt[384*2];
    s_enc_key encrypt;
    t_32B H_encrypt;
    t_32B rand_z;
} s_dec_key_512_t;

typedef union {
    s_dec_key_512_t pola;
    uint8_t bajty[768*2+96];
} u_dec_key;

typedef struct {
    SpongeState SHA_ctx;
    PolyBlock WorkingPolynomials[6];
    u_dec_key dec_key;
    s_enc_key enc_key;
    
    t_32B working32;
    t_32B message;
    t_32B ss_key;
    
    uint8_t ciphertext[32*(10*2+4)];
    // 6568B
} MLKEM_512_ctx; 

void KeyGen_internal(MLKEM_512_ctx* ctx, uint8_t* rand_d, uint8_t* rand_z);
void Encaps_internal(MLKEM_512_ctx* ctx, uint8_t* rand_m);
uint8_t Decaps_internal(MLKEM_512_ctx* ctx);

#ifdef	__cplusplus
}
#endif

#endif	/* ML_KEM_H */

