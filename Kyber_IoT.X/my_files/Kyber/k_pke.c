#include "k_pke.h"

#include "NTT.h"
#include "SHA3.h"
#include "byte_operations.h"

uint8_t k = KyberK;
uint8_t eta1 = KyberEta1;
uint8_t eta2 =  KyberEta2;
uint8_t Du = KyberDu;
uint8_t Dv = KyberDv;

void SampleNTT(SpongeState* ctx, PolyBlock* OutputPoly, uint8_t* input_bytes/*[34]*/){
   SHAKE128_Init(ctx, 168, 0x1F);
   SHAKE128_Absorb(ctx, input_bytes, 34);
   SHAKE128_PadAbsorb(ctx);
   uint16_t j = 0;
   uint16_t d1, d2;
   uint8_t C[3];
   while(j<256){
       SHAKE128_Squeeze(ctx, C, 3);
       d1 = C[0] + 256*(C[1] & (16-1));
       d2 = (C[1]>>4) + 16*C[2];
       if(d1<KyberQ){
           OutputPoly->coeffs[j] = d1;
           j++;
       }
       if((d2<KyberQ) && (j<256)){
           OutputPoly->coeffs[j] = d2;
           j++;
       }
   }
}

void KPKE_KeyGen(SpongeState* ctx,
                 PolyBlock* Polynomials,
                 uint8_t* randomness, 
                 uint8_t* enc_key_out/*[384*2+32]*/, 
                 uint8_t* dec_key_out/*[384*2]*/
                ){
    uint8_t rho_ji[34];
    uint8_t sigma[32];
    
    uint8_t N = 0;
    
    PolyBlock* WorkingPoly1 = &Polynomials[0];
    PolyBlock* WorkingPoly2 = &Polynomials[1]; 
    PolyBlock* s = &Polynomials[2];
    PolyBlock* e_t = &Polynomials[k+2];
    
    uint8_t* WorkingBytes = (uint8_t*)WorkingPoly1/*max 1024 bajty*/;
    
    //Hashowanie G
    SHAKE128_Init(ctx, 72, 0x06);
    SHAKE128_Absorb(ctx, randomness, 32);
    SHAKE128_Absorb(ctx, &k, 1);
    SHAKE128_PadAbsorb(ctx);
    SHAKE128_Squeeze(ctx, rho_ji, 32);
    SHAKE128_Squeeze(ctx, sigma, 32);
    
    for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta1, sigma, N);
        SamplePolyCBD(&s[i], WorkingBytes, 64*eta1, eta1);
        NTT_TRA(&s[i]);
        N++;
    }
    
    for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta1, sigma, N);
        SamplePolyCBD(&e_t[i], WorkingBytes, 64*eta1, eta1);
        NTT_TRA(&e_t[i]);
        N++;
    }
    
    for(uint8_t i = 0; i<k; i++){
        for(uint8_t j = 0; j<k; j++){
            rho_ji[32] = i;
            rho_ji[33] = j;
            SampleNTT(ctx, WorkingPoly1, rho_ji);
            MultiplyNTT(WorkingPoly1, &s[i], WorkingPoly2);
            AddNTT(&e_t[j], WorkingPoly2, &e_t[j]);
        }
    }
    
    for(uint8_t i = 0; i<k; i++){
        ByteEncode(&e_t[i], &enc_key_out[384*i], 384, 12);
        
        ByteEncode(&s[i], &dec_key_out[384*i], 384, 12);
    }
    
    for(uint8_t i = 0; i<32; i++){
        enc_key_out[384*k+i] = rho_ji[i];
    }
}

void KPKE_Encrypt(SpongeState* ctx,
                  PolyBlock* Polynomials/*[6]*/,
               
                  uint8_t* enc_key_in/*[384*2+32]*/,
                  uint8_t* message/*[32]*/,
                  uint8_t* randomness,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/){
    
    uint8_t N = 0;
    
    uint8_t rho_ji[34];
    
    PolyBlock* WorkingPoly = &Polynomials[0];
    PolyBlock* e12_u = &Polynomials[2];
    PolyBlock* y = &Polynomials[2+k];
    
    uint8_t* WorkingBytes = (uint8_t*)WorkingPoly /*max 1024 bajty*/;
    
    for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta1, randomness, N);
        SamplePolyCBD(&y[i], WorkingBytes, 64*eta1, eta1);
        NTT_TRA(&y[i]);
        N++;
    }
    
   for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta2, randomness, N);
        SamplePolyCBD(&e12_u[i], WorkingBytes, 64*eta2, eta2);
        N++;
    } 
    
    for(uint8_t i = 0; i<32; i++){
        rho_ji[i] = enc_key_in[384*k + i];
    }
    
    for(uint8_t i = 0; i<k; i++){
        for(uint8_t j = 0; j<k; j++){
            rho_ji[32] = j;
            rho_ji[33] = i;
            SampleNTT(ctx, &WorkingPoly[0], rho_ji);
            MultiplyNTT(&WorkingPoly[0], &y[i], &WorkingPoly[1]);
            NTT_INV(&WorkingPoly[1]);
            AddNTT(&e12_u[j], &WorkingPoly[1], &e12_u[j]);
        }
    }
    
    for(uint8_t i = 0; i<k; i++){
        CompressPoly(&e12_u[i], Du);
        ByteEncode(&e12_u[i], &ciphertext[32*Du*i], 32*Du, Du);
    }
    
    PRF_ETA(ctx, WorkingBytes, eta2, randomness, N);
    SamplePolyCBD(&e12_u[0], WorkingBytes, 64*eta2, eta2);
    
    ByteDecode(&e12_u[1], message, 32, 1);
    DecompressPoly(&e12_u[1], 1);
    
    AddNTT(&e12_u[0], &e12_u[1], &e12_u[0]);
    
    for(uint8_t i = 0; i<k; i++){
        ByteDecode(&WorkingPoly[0], &enc_key_in[384*i], 384, 12);
        MultiplyNTT(&WorkingPoly[0], &y[i], &WorkingPoly[1]);
        NTT_INV(&WorkingPoly[1]);
        AddNTT(&e12_u[0], &WorkingPoly[1], &e12_u[0]);
    }
    
    CompressPoly(&e12_u[0], Dv);
    ByteEncode(&e12_u[0], &ciphertext[32*Du*k], 32*Dv, Dv);
 }

void KPKE_Decrypt(uint8_t* dec_key_in/*[384*k]*/,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/,
                  uint8_t* message/*[32]*/,
                  PolyBlock* Polynomials){

    PolyBlock* v_w = &Polynomials[0];
    PolyBlock* s = &Polynomials[1];
    PolyBlock* u = &Polynomials[2];
    PolyBlock* WorkingPoly = &Polynomials[3];
    
    ByteDecode(v_w, &ciphertext[32*Du*k], 32*Dv, Dv);
    DecompressPoly(v_w, Dv);
    
    for(uint8_t i = 0; i<k; i++){
        ByteDecode(u, &ciphertext[32*Du*i], 32*Du, Du);
        DecompressPoly(u, Du);
        NTT_TRA(u);
        
        ByteDecode(s, &dec_key_in[384*i], 384, 12);
        
        MultiplyNTT(u, s, WorkingPoly);
        NTT_INV(WorkingPoly);
        
        SubNTT(v_w, WorkingPoly, v_w);
    }
    
    CompressPoly(v_w, 1);
    ByteEncode(v_w, message, 32, 1);
}

uint8_t KPKE_Encrypt_Verify(SpongeState* ctx,
                  PolyBlock* Polynomials/*[6]*/,
               
                  uint8_t* enc_key_in/*[384*2+32]*/,
                  uint8_t* message/*[32]*/,
                  uint8_t* randomness,
                  uint8_t* ciphertext/*[32*(du*k+dv)]*/){
    
    uint8_t diff = 0;
    uint16_t offset = 0;
    
    uint8_t N = 0;
    
    uint8_t rho_ji[34];
    
    PolyBlock* WorkingPoly = &Polynomials[0];
    PolyBlock* e12_u = &Polynomials[2];
    PolyBlock* y = &Polynomials[2+k];
    
    uint8_t* WorkingBytes = (uint8_t*)WorkingPoly /*max 1024 bajty*/;
    
    for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta1, randomness, N);
        SamplePolyCBD(&y[i], WorkingBytes, 64*eta1, eta1);
        NTT_TRA(&y[i]);
        N++;
    }
    
    for(uint8_t i = 0; i<k; i++){
        PRF_ETA(ctx, WorkingBytes, eta2, randomness, N);
        SamplePolyCBD(&e12_u[i], WorkingBytes, 64*eta2, eta2);
        N++;
    } 
    
    for(uint8_t i = 0; i<32; i++){
        rho_ji[i] = enc_key_in[384*k + i];
    }
    
    for(uint8_t i = 0; i<k; i++){
        for(uint8_t j = 0; j<k; j++){
            rho_ji[32] = j;
            rho_ji[33] = i;
            SampleNTT(ctx, &WorkingPoly[0], rho_ji);
            MultiplyNTT(&WorkingPoly[0], &y[i], &WorkingPoly[1]);
            NTT_INV(&WorkingPoly[1]);
            AddNTT(&e12_u[j], &WorkingPoly[1], &e12_u[j]);
        }
    }
    
    for(uint8_t i = 0; i<k; i++){
        CompressPoly(&e12_u[i], Du);
        ByteEncode(&e12_u[i], WorkingBytes, 32*Du, Du);
        for(uint16_t b = 0; b < 32*Du; b++){
            diff |= WorkingBytes[b] ^ ciphertext[offset+b];
        }
        offset += 32*Du;
    }
    
    PRF_ETA(ctx, WorkingBytes, eta2, randomness, N);
    SamplePolyCBD(&e12_u[0], WorkingBytes, 64*eta2, eta2);
    
    ByteDecode(&e12_u[1], message, 32, 1);
    DecompressPoly(&e12_u[1], 1);
    
    AddNTT(&e12_u[0], &e12_u[1], &e12_u[0]);
    
    for(uint8_t i = 0; i<k; i++){
        ByteDecode(&WorkingPoly[0], &enc_key_in[384*i], 384, 12);
        MultiplyNTT(&WorkingPoly[0], &y[i], &WorkingPoly[1]);
        NTT_INV(&WorkingPoly[1]);
        AddNTT(&e12_u[0], &WorkingPoly[1], &e12_u[0]);
    }
    
    CompressPoly(&e12_u[0], Dv);
    ByteEncode(&e12_u[0], WorkingBytes, 32*Dv, Dv);
    for(uint16_t b = 0; b < 32*Dv; b++){
        diff |= WorkingBytes[b] ^ ciphertext[offset+b];
    }
    
    return diff;
 }