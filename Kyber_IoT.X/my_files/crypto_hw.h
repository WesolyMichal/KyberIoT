#ifndef CRYPTO_HW_H
#define CRYPTO_HW_H

#include <stdint.h>
#include <stdbool.h>
#include "../mcc_generated_files/cryptoauthlib/lib/atca_status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the onboard ATECC608A crypto co-processor over I2C.
 * @note  Must be called after SYSTEM_Initialize() (interrupts enabled).
 * @return true if the ATECC608A responded and initialized, false otherwise.
 */
bool CryptoHW_Init(void);

/**
 * @brief Generate 32 random bytes from the ATECC608A hardware TRNG.
 *        Matches the 32-byte seed size required by MLKEM_KeyGen().
 */
ATCA_STATUS CryptoHW_GetRandom32(uint8_t out32[32]);

/**
 * @brief Fill a buffer of arbitrary length using the ATECC608A TRNG.
 */
ATCA_STATUS CryptoHW_GetRandom(uint8_t *buf, uint16_t len);

/**
 * @brief AES-128 ECB single-block (16-byte) encrypt using ATECC608A TempKey.
 */
ATCA_STATUS CryptoHW_AesEcbEncrypt(const uint8_t key16[16],
                                   const uint8_t in16[16],
                                   uint8_t out16[16]);

/**
 * @brief AES-128 ECB single-block (16-byte) decrypt using ATECC608A TempKey.
 */
ATCA_STATUS CryptoHW_AesEcbDecrypt(const uint8_t key16[16],
                                   const uint8_t in16[16],
                                   uint8_t out16[16]);

/**
 * @brief AES-128 CBC encrypt using ATECC608A TempKey.
 * @param len Must be a positive multiple of 16 bytes.
 */
ATCA_STATUS CryptoHW_AesCbcEncrypt(const uint8_t key16[16],
                                   const uint8_t iv16[16],
                                   const uint8_t *in,
                                   uint8_t *out,
                                   uint16_t len);

/**
 * @brief AES-128 CBC decrypt using ATECC608A TempKey.
 * @param len Must be a positive multiple of 16 bytes.
 */
ATCA_STATUS CryptoHW_AesCbcDecrypt(const uint8_t key16[16],
                                   const uint8_t iv16[16],
                                   const uint8_t *in,
                                   uint8_t *out,
                                   uint16_t len);

/**
 * @brief Run hardware TRNG + NIST FIPS-197 AES-128 KAT + CBC round-trip test.
 * @return true if all checks pass.
 */
bool CryptoHW_SelfTest(void);

#ifdef __cplusplus
}
#endif

#endif /* CRYPTO_HW_H */
