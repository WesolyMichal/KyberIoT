/* 
 * File:   k_pke.h
 * Author: mwes
 *
 * Created on December 4, 2026, 7:19 PM
 */

#ifndef K_PKE_H
#define	K_PKE_H

#include "ml_kem_const.h"
#include "SHA3.h"

#ifdef	__cplusplus
extern "C" {
#endif

void KPKE_KeyGen(SpongeState* ctx,
                 PolyBlock* Polynomials/*[6]*/,
        
                 uint8_t* randomness/*[32]*/, 
                 uint8_t* enc_key_out/*[384*2+32]*/, 
                 uint8_t* dec_key_out/*[384*2]*/);

void KPKE_Encrypt(SpongeState* ctx,
                  PolyBlock* Polynomials/*[6]*/,
               
                  uint8_t* enc_key_in/*[384*2+32]*/,
                  uint8_t* message/*[32]*/,
                  uint8_t* randomness/*[32]*/,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/);

void KPKE_Decrypt(uint8_t* dec_key_in/*[384*k]*/,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/,
                  uint8_t* message/*[32]*/,
                  PolyBlock* Polynomials/*[4]*/);

uint8_t KPKE_Encrypt_Verify(SpongeState* ctx,
                  PolyBlock* Polynomials/*[6]*/,
               
                  uint8_t* enc_key_in/*[384*2+32]*/,
                  uint8_t* message/*[32]*/,
                  uint8_t* randomness,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/);

#ifdef	__cplusplus
}
#endif

#endif	/* K_PKE_H */

