# `my_files/sh1106.h` & `my_files/Kyber/` Integration Notes

This document records the small targeted fixes made (or identified) in pre-existing files during integration.

---

## 1. `my_files/sh1106.h` — `SH1106_COLUMN_OFFSET` (`2` → `0`)

### What Was Happening
When displaying a 128×64 image on the OLED, the rightmost columns wrapped around and appeared on the left edge (looking like the picture was shifted right by 2–3 pixels).

### Why
- The original **SH1106** controller has **132 columns** of internal display RAM, where a 128-pixel glass panel is typically wired to columns `2..129` — hence `SH1106_COLUMN_OFFSET = 2`.
- Many 128×64 I²C OLED modules (such as **SSD1306**-based panels or certain clones) only have **128 columns** of RAM (`0..127`). When you command them to start writing at column `2` and send 128 bytes:
  - Bytes `0..125` land in columns `2..127`.
  - Bytes `126..127` overflow past column `127` and **wrap around** to columns `0..1` on the left!
  - On the built-in padlock demo bitmap (which has a 1-pixel white border on both left and right edges), columns `0..2` become `black (old 126), white (old 127), white (old 0)`, visually looking like a 3-pixel shift/wrap.
- Because even a 1-byte offset inside AES-128-CBC ciphertext would produce total random static noise (never a clean shifted picture), the bug was strictly in the display column offset, not in Python, MQTT, or decryption.

### Fix Applied
Changed line 60 of `my_files/sh1106.h`:
```c
#ifndef SH1106_COLUMN_OFFSET
#define SH1106_COLUMN_OFFSET        0
#endif
```

---

## 2. `my_files/Kyber/byte_operations.c` — `CompressPoly()` Reciprocal Constant

### What Was Happening
When `MLKEM_KeyGen` → `kyber_py`'s `ML_KEM_512.encaps(ek)` → `MLKEM_Decaps` ran:
- All 800 bytes of `ek` matched `kyber_py` exactly (`crc32` identical).
- All 768 bytes of `ct` arrived over Wi-Fi intact (`sum` identical).
- Local `MLKEM_KeyGen` → `MLKEM_Encaps` → `MLKEM_Decaps` on the PIC passed (`self_d = 0`).
- Yet `MLKEM_Decaps()` on `kyber_py`'s ciphertext **always returned `255`** (implicit rejection)!

### Why
FIPS-203 defines:
$$\text{Compress}_d(x) = \left\lfloor \frac{2^d \cdot x + 1664}{3329} \right\rfloor \bmod 2^d$$

To avoid slow division, `CompressPoly()` multiplied by a fixed-point reciprocal `C / 2^31`:
- **Old value:** `644972ULL` (`644972 / 2^31 = 1 / 3329.576...`)
- **Correct value:** `2^31 / 3329 = 645083.703...` → `645084ULL`
- **Alternative exact form (zero approximation error):** `(((uint32_t)val << d) + 1664U) / KyberQ`

At `d = 10` (`Du = 10`, 512 coefficients per ciphertext), the error in `644972` caused ~8–9% of coefficients (~45 out of 512 in `u`) to round to the wrong integer. Local self-tests still passed because *both* `KPKE_Encrypt` and `KPKE_Encrypt_Verify` used the same wrong constant.

Updated in `my_files/Kyber/byte_operations.c` to `645084ULL`.

---

## 3. `my_files/Kyber/ml_kem_const.c` — `modQ()` 16-Bit Shift Width

On **XC16** (`PIC24`), plain integer literal `1` has type **16-bit signed `int`**. In `modQ()` line 6:
```c
int32_t t = ((int64_t)v * a + (1 << 25)) >> 26;
```
Shifting a 16-bit `int` left by `25` bits is **undefined behavior in C** (evaluates to `0` on XC16 instead of `33554432`). It should be `(1LL << 25)` (or `(1L << 25)`).
