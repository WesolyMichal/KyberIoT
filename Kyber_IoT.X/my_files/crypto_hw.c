#include "crypto_hw.h"
#include <string.h>
#include "../mcc_generated_files/cloud/crypto_client/cryptoauthlib_main.h"
#include "../mcc_generated_files/cloud/crypto_client/crypto_client.h"
#include "../mcc_generated_files/cryptoauthlib/lib/basic/atca_basic.h"

static ATCA_STATUS load_aes_key_to_tempkey(const uint8_t key16[16])
{
    uint8_t key32[32];

    if (key16 == NULL)
    {
        return ATCA_BAD_PARAM;
    }

    memset(key32, 0, sizeof(key32));
    memcpy(key32, key16, 16);

    /* Load into TempKey so we don't depend on writable/unlocked EEPROM slots. */
    return atcab_nonce_load(NONCE_MODE_TARGET_TEMPKEY, key32, sizeof(key32));
}

bool CryptoHW_Init(void)
{
    cryptoauthlib_init();
    return (cryptoDeviceInitialized == true);
}

ATCA_STATUS CryptoHW_GetRandom32(uint8_t out32[32])
{
    if (out32 == NULL)
    {
        return ATCA_BAD_PARAM;
    }
    return atcab_random(out32);
}

ATCA_STATUS CryptoHW_GetRandom(uint8_t *buf, uint16_t len)
{
    uint8_t chunk[32];
    uint16_t offset = 0;

    if (buf == NULL && len > 0)
    {
        return ATCA_BAD_PARAM;
    }

    while (offset < len)
    {
        ATCA_STATUS status = atcab_random(chunk);
        uint16_t copy_len = len - offset;
        if (status != ATCA_SUCCESS)
        {
            return status;
        }
        if (copy_len > sizeof(chunk))
        {
            copy_len = sizeof(chunk);
        }
        memcpy(buf + offset, chunk, copy_len);
        offset += copy_len;
    }

    return ATCA_SUCCESS;
}

ATCA_STATUS CryptoHW_AesEcbEncrypt(const uint8_t key16[16],
                                   const uint8_t in16[16],
                                   uint8_t out16[16])
{
    ATCA_STATUS status;

    if (in16 == NULL || out16 == NULL)
    {
        return ATCA_BAD_PARAM;
    }

    status = load_aes_key_to_tempkey(key16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    return atcab_aes_encrypt(ATCA_TEMPKEY_KEYID, 0, in16, out16);
}

ATCA_STATUS CryptoHW_AesEcbDecrypt(const uint8_t key16[16],
                                   const uint8_t in16[16],
                                   uint8_t out16[16])
{
    ATCA_STATUS status;

    if (in16 == NULL || out16 == NULL)
    {
        return ATCA_BAD_PARAM;
    }

    status = load_aes_key_to_tempkey(key16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    return atcab_aes_decrypt(ATCA_TEMPKEY_KEYID, 0, in16, out16);
}

ATCA_STATUS CryptoHW_AesCbcEncrypt(const uint8_t key16[16],
                                   const uint8_t iv16[16],
                                   const uint8_t *in,
                                   uint8_t *out,
                                   uint16_t len)
{
    atca_aes_cbc_ctx_t ctx;
    ATCA_STATUS status;
    uint16_t offset;

    if (iv16 == NULL || in == NULL || out == NULL || len == 0 || (len % 16) != 0)
    {
        return ATCA_BAD_PARAM;
    }

    status = load_aes_key_to_tempkey(key16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    status = atcab_aes_cbc_init(&ctx, ATCA_TEMPKEY_KEYID, 0, iv16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    for (offset = 0; offset < len; offset += 16)
    {
        status = atcab_aes_cbc_encrypt_block(&ctx, in + offset, out + offset);
        if (status != ATCA_SUCCESS)
        {
            return status;
        }
    }

    return ATCA_SUCCESS;
}

ATCA_STATUS CryptoHW_AesCbcDecrypt(const uint8_t key16[16],
                                   const uint8_t iv16[16],
                                   const uint8_t *in,
                                   uint8_t *out,
                                   uint16_t len)
{
    atca_aes_cbc_ctx_t ctx;
    ATCA_STATUS status;
    uint16_t offset;

    if (iv16 == NULL || in == NULL || out == NULL || len == 0 || (len % 16) != 0)
    {
        return ATCA_BAD_PARAM;
    }

    status = load_aes_key_to_tempkey(key16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    status = atcab_aes_cbc_init(&ctx, ATCA_TEMPKEY_KEYID, 0, iv16);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    for (offset = 0; offset < len; offset += 16)
    {
        status = atcab_aes_cbc_decrypt_block(&ctx, in + offset, out + offset);
        if (status != ATCA_SUCCESS)
        {
            return status;
        }
    }

    return ATCA_SUCCESS;
}

#define CRYPTO_HW_SIGN_SLOT 0

ATCA_STATUS CryptoHW_GetPublicKey(uint8_t pubkey64[64])
{
    if (pubkey64 == NULL)
    {
        return ATCA_BAD_PARAM;
    }
    return atcab_get_pubkey(CRYPTO_HW_SIGN_SLOT, pubkey64);
}

ATCA_STATUS CryptoHW_Sha256(const uint8_t *msg, uint16_t len, uint8_t digest32[32])
{
    if (digest32 == NULL || (msg == NULL && len > 0))
    {
        return ATCA_BAD_PARAM;
    }
    return atcab_sha(len, msg, digest32);
}

ATCA_STATUS CryptoHW_Sha256Pair(const uint8_t *a, uint16_t a_len,
                                const uint8_t *b, uint16_t b_len,
                                uint8_t digest32[32])
{
    atca_sha256_ctx_t ctx;
    ATCA_STATUS status;

    if (digest32 == NULL || (a == NULL && a_len > 0) || (b == NULL && b_len > 0))
    {
        return ATCA_BAD_PARAM;
    }

    status = atcab_hw_sha2_256_init(&ctx);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }
    if (a_len > 0)
    {
        status = atcab_hw_sha2_256_update(&ctx, a, a_len);
        if (status != ATCA_SUCCESS)
        {
            return status;
        }
    }
    if (b_len > 0)
    {
        status = atcab_hw_sha2_256_update(&ctx, b, b_len);
        if (status != ATCA_SUCCESS)
        {
            return status;
        }
    }
    return atcab_hw_sha2_256_finish(&ctx, digest32);
}

ATCA_STATUS CryptoHW_SignDigest(const uint8_t digest32[32], uint8_t sig64[64])
{
    if (digest32 == NULL || sig64 == NULL)
    {
        return ATCA_BAD_PARAM;
    }
    return atcab_sign(CRYPTO_HW_SIGN_SLOT, digest32, sig64);
}

ATCA_STATUS CryptoHW_SignMessage(const uint8_t *msg, uint16_t len, uint8_t sig64[64])
{
    uint8_t digest[32];
    ATCA_STATUS status;

    if (sig64 == NULL || (msg == NULL && len > 0))
    {
        return ATCA_BAD_PARAM;
    }

    status = CryptoHW_Sha256(msg, len, digest);
    if (status != ATCA_SUCCESS)
    {
        return status;
    }

    return CryptoHW_SignDigest(digest, sig64);
}

ATCA_STATUS CryptoHW_VerifyDigest(const uint8_t digest32[32],
                                  const uint8_t sig64[64],
                                  const uint8_t pubkey64[64],
                                  bool *is_verified)
{
    if (digest32 == NULL || sig64 == NULL || pubkey64 == NULL || is_verified == NULL)
    {
        return ATCA_BAD_PARAM;
    }
    return atcab_verify_extern(digest32, sig64, pubkey64, is_verified);
}

bool CryptoHW_SelfTest(void)
{
    /* NIST FIPS-197 Appendix B AES-128 test vector */
    static const uint8_t nist_key[16] = {
        0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
        0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c
    };
    static const uint8_t nist_pt[16] = {
        0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
        0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34
    };
    static const uint8_t nist_ct[16] = {
        0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
        0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32
    };

    uint8_t rand1[32], rand2[32];
    uint8_t ct[16], pt[16];
    uint8_t iv[16], cbc_in[32], cbc_ct[32], cbc_pt[32];

    if (CryptoHW_GetRandom32(rand1) != ATCA_SUCCESS ||
        CryptoHW_GetRandom32(rand2) != ATCA_SUCCESS)
    {
        return false;
    }
    if (memcmp(rand1, rand2, 32) == 0)
    {
        return false;
    }

    if (CryptoHW_AesEcbEncrypt(nist_key, nist_pt, ct) != ATCA_SUCCESS)
    {
        return false;
    }
    if (memcmp(ct, nist_ct, 16) != 0)
    {
        return false;
    }

    if (CryptoHW_AesEcbDecrypt(nist_key, ct, pt) != ATCA_SUCCESS)
    {
        return false;
    }
    if (memcmp(pt, nist_pt, 16) != 0)
    {
        return false;
    }

    /* Random-key, random-IV 2-block CBC round-trip */
    if (CryptoHW_GetRandom(iv, sizeof(iv)) != ATCA_SUCCESS)
    {
        return false;
    }
    memcpy(cbc_in, "KyberIoT AES-CBC test payload!!", 32);

    if (CryptoHW_AesCbcEncrypt(rand1, iv, cbc_in, cbc_ct, sizeof(cbc_in)) != ATCA_SUCCESS)
    {
        return false;
    }
    if (CryptoHW_AesCbcDecrypt(rand1, iv, cbc_ct, cbc_pt, sizeof(cbc_ct)) != ATCA_SUCCESS)
    {
        return false;
    }
    if (memcmp(cbc_pt, cbc_in, sizeof(cbc_in)) != 0)
    {
        return false;
    }

    /* Hardware SHA-256 + ECDSA P-256 sign/verify using slot 0 */
    {
        uint8_t pubkey[64], digest[32], sig[64];
        bool verified = false;

        if (CryptoHW_GetPublicKey(pubkey) != ATCA_SUCCESS ||
            CryptoHW_Sha256(cbc_in, sizeof(cbc_in), digest) != ATCA_SUCCESS ||
            CryptoHW_SignDigest(digest, sig) != ATCA_SUCCESS ||
            CryptoHW_VerifyDigest(digest, sig, pubkey, &verified) != ATCA_SUCCESS ||
            !verified)
        {
            return false;
        }
    }

    return true;
}
