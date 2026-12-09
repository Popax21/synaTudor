#include <limits.h>
#include <openssl/ecdsa.h>
#include <openssl/rand.h>
#include "crypt.h"

__winfnc BOOL CryptAcquireContextA(struct crypt_provider **prov, const char *cont_name, const char *prov_name, DWORD prov_type, DWORD flags) {
    switch(prov_type) {
        case PROV_RSA_AES: *prov = &crypt_prov_rsa_aes; return TRUE;
        default: {
            log_warn("CryptAcquireContextA | Couldn't find provider for container '%s' provider '%s' provider type 0x%x flags 0x%x", cont_name, prov_name, prov_type, flags);
            return FALSE;
        }
    }
}
WINAPI(CryptAcquireContextA)

// The adapter's PROV_RSA_FULL context is used for calibration-data hashing.
static struct crypt_provider crypt_prov_rsa_full_hash;

__winfnc BOOL CryptAcquireContextW(struct crypt_provider **prov, const char16_t *container,
                                  const char16_t *provider, DWORD prov_type, DWORD flags) {
    if(prov_type == PROV_RSA_FULL) {
        *prov = &crypt_prov_rsa_full_hash;
        return TRUE;
    }
    if(prov_type == PROV_RSA_AES) {
        *prov = &crypt_prov_rsa_aes;
        return TRUE;
    }

    log_warn("CryptAcquireContextW: unsupported provider type 0x%x (flags 0x%x)", prov_type, flags);
    winerr_set_code(ERROR_NOT_SUPPORTED);
    return FALSE;
}
WINAPI(CryptAcquireContextW)

__winfnc BOOL CryptReleaseContext(struct crypt_provider *prov, DWORD flags) {
    return TRUE;
}
WINAPI(CryptReleaseContext)

__winfnc BOOL CryptImportKey(struct crypt_provider *prov, const BLOBHEADER *data, DWORD data_len, struct crypt_key *pub_key, DWORD flags, struct crypt_key **out) {
    if(!prov->import_key) { winerr_set(); return FALSE; }
    if(pub_key) {
        log_warn("CryptImportKey called with encrypted key data!");
        winerr_set();
        return FALSE;
    }

    if(data_len < sizeof(BLOBHEADER)) { winerr_set_code(ERROR_INSUFFICIENT_BUFFER); return FALSE; }

    //Allocate key
    struct crypt_key *key = (struct crypt_key*) malloc(sizeof(struct crypt_key));
    if(!key) { winerr_set_errno(); return FALSE; }
    key->prov = prov;
    key->key_data = NULL;
    key->alg_id = data->aiKeyAlg;
    memset(key->iv, 0, sizeof(key->iv));

    if(data->bType == type_PLAINTEXTKEYBLOB) {
        //Copy plaintext data
        PLAINTEXTKEYBLOB *blob = (PLAINTEXTKEYBLOB*) data;
        if(data_len < sizeof(*blob) || blob->dwKeySize > data_len - sizeof(*blob)) {
            free(key);
            winerr_set_code(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }

        key->plain_data = malloc(blob->dwKeySize);
        key->plain_size = blob->dwKeySize;
        if(!key->plain_data) {
            winerr_set_errno();
            free(key);
            return FALSE;
        }
        memcpy(key->plain_data, blob+1, blob->dwKeySize);
    } else {
        key->plain_data = NULL;
        key->plain_size = 0;
    }

    //Import key
    if(!prov->import_key(prov, data, data_len, &key->key_data)) {
        winerr_set_errno();
        free(key->plain_data);
        free(key);
        return FALSE;
    }

    *out = key;
    return TRUE;
}
WINAPI(CryptImportKey)

__winfnc BOOL CryptDestroyKey(struct crypt_key *key) {
    if(key->prov->destroy_key) key->prov->destroy_key(key->prov, key->key_data);
    free(key->plain_data);
    free(key);
    return TRUE;
}
WINAPI(CryptDestroyKey)

enum { KP_IV = 1, KP_MODE = 4, CRYPT_MODE_CBC = 1 };

static const EVP_CIPHER *crypt_aes_cbc_cipher(const struct crypt_key *key) {
    if(!key || !key->plain_data) return NULL;
    if(key->alg_id == CALG_AES_128 && key->plain_size == 16) return EVP_aes_128_cbc();
    if(key->alg_id == CALG_AES_192 && key->plain_size == 24) return EVP_aes_192_cbc();
    if(key->alg_id == CALG_AES_256 && key->plain_size == 32) return EVP_aes_256_cbc();
    return NULL;
}

__winfnc BOOL CryptSetKeyParam(struct crypt_key *key, DWORD param, const BYTE *data, DWORD flags) {
    if(!crypt_aes_cbc_cipher(key) || !data || flags) {
        winerr_set_code(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if(param == KP_IV) {
        memcpy(key->iv, data, sizeof(key->iv));
        return TRUE;
    }
    if(param == KP_MODE) {
        DWORD mode;
        memcpy(&mode, data, sizeof(mode));
        if(mode == CRYPT_MODE_CBC) return TRUE;
    }

    winerr_set_code(ERROR_NOT_SUPPORTED);
    return FALSE;
}
WINAPI(CryptSetKeyParam)

static BOOL crypt_aes_cbc_update(struct crypt_key *key, struct crypt_hash *hash, BOOL final,
                                 DWORD flags, BYTE *data, DWORD *size, BOOL encrypt) {
    const EVP_CIPHER *cipher = crypt_aes_cbc_cipher(key);
    // The vendor calls these APIs with complete blocks, without hashing or final padding.
    if(!cipher || hash || final || flags || !data || !size || *size > INT_MAX ||
       *size % sizeof(key->iv)) {
        winerr_set_code(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    if(!*size) return TRUE;

    BYTE next_iv[sizeof(key->iv)];
    BYTE *last_block = data + *size - sizeof(next_iv);
    if(!encrypt) memcpy(next_iv, last_block, sizeof(next_iv));

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int written = 0;
    BOOL ok = ctx && EVP_CipherInit_ex(ctx, cipher, NULL, key->plain_data, key->iv, encrypt)
                  && EVP_CIPHER_CTX_set_padding(ctx, 0)
                  && EVP_CipherUpdate(ctx, data, &written, data, (int) *size)
                  && written == (int) *size;
    EVP_CIPHER_CTX_free(ctx);
    if(!ok) {
        winerr_set();
        return FALSE;
    }

    memcpy(key->iv, encrypt ? last_block : next_iv, sizeof(key->iv));
    return TRUE;
}

__winfnc BOOL CryptEncrypt(struct crypt_key *key, struct crypt_hash *hash, BOOL final,
                          DWORD flags, BYTE *data, DWORD *size, DWORD capacity) {
    if(size && *size > capacity) {
        winerr_set_code(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return crypt_aes_cbc_update(key, hash, final, flags, data, size, TRUE);
}
WINAPI(CryptEncrypt)

__winfnc BOOL CryptDecrypt(struct crypt_key *key, struct crypt_hash *hash, BOOL final,
                          DWORD flags, BYTE *data, DWORD *size) {
    return crypt_aes_cbc_update(key, hash, final, flags, data, size, FALSE);
}
WINAPI(CryptDecrypt)


__winfnc BOOL CryptCreateHash(struct crypt_provider *prov, ALG_ID alg_id, struct crypt_key *key, DWORD flags, struct crypt_hash **out) {
    //Get the algorithm
    struct crypt_hash_algorithm *algo;
    switch(alg_id) {
        case CALG_SHA1: algo = (struct crypt_hash_algorithm*) &crypt_hash_algo_sha1; break;
        case CALG_SHA_256: algo = (struct crypt_hash_algorithm*) &crypt_hash_algo_sha256; break;
        case CALG_SHA_384: algo = (struct crypt_hash_algorithm*) &crypt_hash_algo_sha384; break;
        case CALG_SHA_512: algo = (struct crypt_hash_algorithm*) &crypt_hash_algo_sha512; break;
        case CALG_HMAC: algo = &crypt_hash_algo_hmac; break;
        default: {
            log_warn("CryptCreateHash | Couldn't find algorithm id 0x%x flags 0x%x", alg_id, flags);
            return FALSE;
        }
    }

    //Allocate and create hash
    struct crypt_hash *hash = (struct crypt_hash*) malloc(sizeof(struct crypt_hash));
    if(!hash) { winerr_set_errno(); return FALSE; }
    hash->algo = algo;
    hash->hash_data = NULL;

    if(!algo->create_hash(algo, key, &hash->hash_data)) {
        free(hash);
        return FALSE;
    }

    *out = hash;
    return TRUE;
}
WINAPI(CryptCreateHash)

__winfnc BOOL CryptDestroyHash(struct crypt_hash *hash) {
    if(hash->algo->destroy_hash) hash->algo->destroy_hash(hash->algo, hash->hash_data);
    free(hash);
    return TRUE;
}
WINAPI(CryptDestroyHash)

__winfnc BOOL CryptDuplicateHash(struct crypt_hash *hash, DWORD *reserved, DWORD flags, struct crypt_hash **out) {
    //Allocate and duplicate hash
    struct crypt_hash *nhash = (struct crypt_hash*) malloc(sizeof(struct crypt_hash));
    if(!nhash) { winerr_set_errno(); return FALSE; }
    nhash->algo = hash->algo;
    nhash->hash_data = NULL;

    if(!hash->algo->duplicate_hash(hash->algo, hash->hash_data, &nhash->hash_data)) {
        free(nhash);
        return FALSE;
    }

    *out = nhash;
    return TRUE;
}
WINAPI(CryptDuplicateHash)

__winfnc BOOL CryptGetHashParam(struct crypt_hash *hash, DWORD param, BYTE *data, DWORD *data_len, DWORD flags) {
    size_t buf_size = *data_len;
    BOOL suc = hash->algo->get_hash_param(hash->algo, hash->hash_data, param, data, &buf_size);
    *data_len = (size_t) buf_size;
    return suc;
}
WINAPI(CryptGetHashParam)

__winfnc BOOL CryptSetHashParam(struct crypt_hash *hash, DWORD param, const BYTE *data, DWORD flags) {
    return hash->algo->set_hash_param(hash->algo, hash->hash_data, param, data);
}
WINAPI(CryptSetHashParam)

__winfnc BOOL CryptHashData(struct crypt_hash *hash, const BYTE *data, DWORD data_len, DWORD flags) {
    return hash->algo->update_hash(hash->algo, hash->hash_data, data, data_len);
}
WINAPI(CryptHashData)

__winfnc BOOL CryptEncodeObject(DWORD cert_enc_type, const char *struct_type, void *struct_info, BYTE *enc, DWORD *enc_size) {
    //Handle integer constants
    if(!(((uintptr_t) struct_type) & (128llu << sizeof(uintptr_t)))) {
        switch((uintptr_t) struct_type) {
            case X509_ECC_SIGNATURE: {
                CERT_ECC_SIGNATURE *ecc_sig = (CERT_ECC_SIGNATURE*) struct_info;

                //Create signature
                ECDSA_SIG *sig;
                LIBCRYPTO_ERR(sig = ECDSA_SIG_new());

                BIGNUM *sig_r, *sig_s;
                LIBCRYPTO_ERR(sig_r = BN_new());
                LIBCRYPTO_ERR(sig_s = BN_new());
                LIBCRYPTO_ERR(BN_lebin2bn(ecc_sig->r.pbData, ecc_sig->r.cbData, sig_r));
                LIBCRYPTO_ERR(BN_lebin2bn(ecc_sig->s.pbData, ecc_sig->s.cbData, sig_s));
                LIBCRYPTO_ERR(ECDSA_SIG_set0(sig, sig_r, sig_s));

                //Encode signature
                int sig_size = i2d_ECDSA_SIG(sig, NULL);
                if(enc && *enc_size >= sig_size) {
                    i2d_ECDSA_SIG(sig, &enc);
                } else if(enc) {
                    ECDSA_SIG_free(sig);
                    winerr_set_code(ERROR_INSUFFICIENT_BUFFER);
                    return FALSE;
                }

                ECDSA_SIG_free(sig);
                *enc_size = sig_size;
                return TRUE;
            }
            default: {
                log_debug("CryptEncodeObject | Unsupported arguments! cert_enc_type %x struct_type %lx", cert_enc_type, (uintptr_t) struct_type);
                winerr_set();
                return FALSE;
            }
        }
    }

    log_debug("CryptEncodeObject | Unsupported arguments! cert_enc_type %x struct_type '%s'", cert_enc_type, struct_type);
    winerr_set();
    return FALSE;
}
WINAPI(CryptEncodeObject)

__winfnc BOOL CryptDecodeObject(DWORD cert_enc_type, const char *struct_type, const BYTE *enc, DWORD enc_size, DWORD flags, void *struct_info, DWORD *struct_info_size) {
    //Handle integer constants
    if(!(((uintptr_t) struct_type) & (128llu << sizeof(uintptr_t)))) {
        switch((uintptr_t) struct_type) {
            case X509_ECC_SIGNATURE: {
                //Decode signature
                ECDSA_SIG *sig;
                LIBCRYPTO_ERR(sig = d2i_ECDSA_SIG(NULL, &enc, (long) enc_size));

                //Store signature
                const BIGNUM *sig_r = ECDSA_SIG_get0_r(sig), *sig_s = ECDSA_SIG_get0_s(sig);
                int sig_size = sizeof(CERT_ECC_SIGNATURE) + BN_num_bytes(sig_r) + BN_num_bytes(sig_s);
                if(struct_info && *struct_info_size >= sig_size) {
                    CERT_ECC_SIGNATURE *ecc_sig = (CERT_ECC_SIGNATURE*) struct_info;
                    ecc_sig->r.cbData = BN_num_bytes(sig_r);
                    ecc_sig->r.pbData = (BYTE*) struct_info + sizeof(CERT_ECC_SIGNATURE);
                    ecc_sig->s.cbData = BN_num_bytes(sig_s);
                    ecc_sig->s.pbData = (BYTE*) struct_info + sizeof(CERT_ECC_SIGNATURE) + ecc_sig->r.cbData;
                    LIBCRYPTO_ERR(BN_bn2lebinpad(sig_r, ecc_sig->r.pbData, ecc_sig->r.cbData));
                    LIBCRYPTO_ERR(BN_bn2lebinpad(sig_s, ecc_sig->s.pbData, ecc_sig->s.cbData));
                } else if(struct_info) { winerr_set_code(ERROR_INSUFFICIENT_BUFFER); return FALSE; }

                *struct_info_size = sig_size;
                ECDSA_SIG_free(sig);
                return TRUE;
            }
            default: {
                log_debug("CryptDecodeObject | Unsupported arguments! cert_enc_type %x struct_type %lx", cert_enc_type, (uintptr_t) struct_type);
                winerr_set();
                return FALSE;
            }
        }
    }

    log_debug("CryptDecodeObject | Unsupported arguments! cert_enc_type %x struct_type '%s'", cert_enc_type, struct_type);
    winerr_set();
    return FALSE;
}
WINAPI(CryptDecodeObject)

__winfnc BOOL CryptProtectData(DATA_BLOB *in, const char16_t *descr, DATA_BLOB *entropy, void *reserved, void *prompt_struct, DWORD flags, DATA_BLOB *out) {
    out->cbData = in->cbData;
    out->pbData = (BYTE*) malloc(in->cbData);
    if(!out->pbData) { winerr_set_errno(); return FALSE; }
    memcpy(out->pbData, in->pbData, in->cbData);
    return TRUE;
}
WINAPI(CryptProtectData)

__winfnc BOOL CryptUnprotectData(DATA_BLOB *in, const char16_t *descr, DATA_BLOB *entropy, void *reserved, void *prompt_struct, DWORD flags, DATA_BLOB *out) {
    out->cbData = in->cbData;
    out->pbData = (BYTE*) malloc(in->cbData);
    if(!out->pbData) { winerr_set_errno(); return FALSE; }
    memcpy(out->pbData, in->pbData, in->cbData);
    return TRUE;
}
WINAPI(CryptUnprotectData)

__winfnc BOOL CryptProtectMemory(void *data, DWORD size, DWORD flags) {
    return TRUE;
}
WINAPI(CryptProtectMemory);

__winfnc BOOL CryptUnprotectMemory(void *data, DWORD size, DWORD flags) {
    return TRUE;
}
WINAPI(CryptUnprotectMemory);

__winfnc BOOL CryptGenRandom(HANDLE prov, DWORD len, BYTE *buf) {
    LIBCRYPTO_ERR(RAND_bytes(buf, (int) len));
    return TRUE;
}
WINAPI(CryptGenRandom)