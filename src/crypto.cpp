#include "crypto.hpp"
#include "reader.hpp"
#include <openssl/aes.h>
#include <openssl/bn.h>
#include <openssl/cmac.h>
#include <openssl/crypto.h>
#include <openssl/des.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

namespace slate {
namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("Encryption is not available");
}
struct FreeBn {
    void operator()(BIGNUM* n) const { BN_clear_free(n); }
};
using Number = std::unique_ptr<BIGNUM, FreeBn>;
Number number(View v) {
    Number n(BN_bin2bn(v.data(), int(v.size()), nullptr));
    require(n != nullptr);
    return n;
}
Bytes padded(const BIGNUM* n, size_t size) {
    Bytes out(size);
    require(BN_bn2binpad(n, out.data(), int(size)) == int(size));
    return out;
}
Bytes digest(const EVP_MD* kind, std::initializer_list<View> parts) {
    Bytes out(size_t(EVP_MD_size(kind)));
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> c(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(c && EVP_DigestInit_ex(c.get(), kind, nullptr));
    for (auto& p : parts)
        require(EVP_DigestUpdate(c.get(), p.data(), p.size()));
    require(EVP_DigestFinal_ex(c.get(), out.data(), nullptr));
    return out;
}
// VNC reverses the bits of each key byte.
struct VncKey {
    DES_key_schedule schedule;
    explicit VncKey(const Byte key[8]) {
        DES_cblock reversed;
        for (int i = 0; i < 8; ++i) {
            unsigned b = key[i], r = 0;
            for (int n = 0; n < 8; ++n, b >>= 1)
                r = r << 1 | (b & 1);
            reversed[i] = Byte(r);
        }
        DES_set_key_unchecked(&reversed, &schedule);
        wipe(reversed, 8);
    }
    ~VncKey() { wipe(&schedule, sizeof(schedule)); }
    void block(const Byte* in, Byte* out, int direction) {
        DES_cblock a, b;
        std::memcpy(a, in, 8);
        DES_ecb_encrypt(&a, &b, &schedule, direction);
        std::memcpy(out, b, 8);
    }
};
struct Exchange {
    Bytes publicKey, shared;
};
Exchange exchange(View generator, View prime, View serverKey) {
    const size_t size = prime.size();
    const Number g = number(generator), p = number(prime), theirs = number(serverKey);
    if (BN_num_bits(p.get()) < 32 || !BN_is_odd(p.get()) || BN_cmp(theirs.get(), p.get()) >= 0 ||
        BN_is_zero(theirs.get()) || BN_is_one(theirs.get()))
        throw Violation("The server sent an unusable key");
    std::unique_ptr<BN_CTX, decltype(&BN_CTX_free)> c(BN_CTX_new(), BN_CTX_free);
    Bytes secret(size);
    randomize(secret);
    const Number x = number(secret), mine(BN_new()), result(BN_new());
    wipe(secret.data(), secret.size());
    require(c && mine && result &&
            BN_mod_exp_mont_consttime(mine.get(), g.get(), x.get(), p.get(), c.get(), nullptr) &&
            BN_mod_exp_mont_consttime(result.get(), theirs.get(), x.get(), p.get(), c.get(), nullptr));
    return {padded(mine.get(), size), padded(result.get(), size)};
}
// Random bytes hide how long the text is.
void place(std::span<Byte> to, const std::string& text) {
    randomize(to);
    const size_t n = std::min(text.size(), to.size() - 1);
    std::memcpy(to.data(), text.data(), n);
    to[n] = 0;
}
} // namespace

void randomize(std::span<Byte> out) {
    require(RAND_bytes(out.data(), int(out.size())) == 1);
}
void wipe(void* p, size_t n) {
    if (n) OPENSSL_cleanse(p, n);
}
Bytes sha1(std::initializer_list<View> parts) {
    return digest(EVP_sha1(), parts);
}
Bytes sha256(std::initializer_list<View> parts) {
    return digest(EVP_sha256(), parts);
}
std::string base64(View v) {
    std::string out((v.size() + 2) / 3 * 4 + 1, 0);
    out.resize(size_t(EVP_EncodeBlock(reinterpret_cast<Byte*>(out.data()), v.data(), int(v.size()))));
    return out;
}

std::array<Byte, 16> vncResponse(const Byte challenge[16], const std::string& password) {
    Byte key[8]{};
    std::memcpy(key, password.data(), std::min<size_t>(8, password.size()));
    VncKey des(key);
    wipe(key, 8);
    std::array<Byte, 16> out;
    des.block(challenge, out.data(), DES_ENCRYPT);
    des.block(challenge + 8, out.data() + 8, DES_ENCRYPT);
    return out;
}
std::string revealPassword(const std::string& hex) {
    if (hex.size() < 16 || hex.find_first_not_of("0123456789abcdefABCDEF") != hex.npos) return {};
    Byte data[8];
    for (size_t i = 0; i < 8; ++i)
        data[i] = Byte(std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    constexpr Byte known[8]{23, 82, 107, 6, 35, 78, 88, 7};
    VncKey(known).block(data, data, DES_DECRYPT);
    std::string out(reinterpret_cast<char*>(data), 8);
    return out.substr(0, out.find('\0'));
}

Bytes appleLogin(View generator, View prime, View serverKey, const std::string& user,
                 const std::string& password) {
    auto keys = exchange(generator, prime, serverKey);
    Bytes key = digest(EVP_md5(), {keys.shared}), plain(128), out(128);
    place({plain.data(), 64}, user);
    place({plain.data() + 64, 64}, password);
    AES_KEY aes;
    AES_set_encrypt_key(key.data(), 128, &aes);
    for (size_t i = 0; i < 128; i += 16)
        AES_encrypt(plain.data() + i, out.data() + i, &aes);
    wipe(&aes, sizeof(aes));
    wipe(plain.data(), plain.size());
    wipe(keys.shared.data(), keys.shared.size());
    out.insert(out.end(), keys.publicKey.begin(), keys.publicKey.end());
    return out;
}
Bytes windowsLogin(View generator, View prime, View serverKey, const std::string& user,
                   const std::string& password) {
    auto keys = exchange(generator, prime, serverKey);
    Bytes plain(256 + 64), out = keys.publicKey;
    place({plain.data(), 256}, user);
    place({plain.data() + 256, 64}, password);
    VncKey des(keys.shared.data());
    // Each of the two texts is a chain that starts from the shared key.
    for (const auto& [start, size] : {std::pair<size_t, size_t>{0, 256}, {256, 64}}) {
        Byte last[8];
        std::memcpy(last, keys.shared.data(), 8);
        for (size_t i = start; i < start + size; i += 8) {
            for (size_t n = 0; n < 8; ++n)
                last[n] ^= plain[i + n];
            des.block(last, last, DES_ENCRYPT);
            out.insert(out.end(), last, last + 8);
        }
    }
    wipe(plain.data(), plain.size());
    wipe(keys.shared.data(), keys.shared.size());
    return out;
}

struct Eax::State {
    EVP_CIPHER_CTX* stream = EVP_CIPHER_CTX_new();
    CMAC_CTX* mac = CMAC_CTX_new();
    Bytes key;
    Byte nonce[16]{}; // Counts messages, least significant byte first.
    ~State() {
        EVP_CIPHER_CTX_free(stream);
        CMAC_CTX_free(mac);
        wipe(key.data(), key.size());
    }
    void omac(Byte kind, View data, Byte out[16]) {
        Byte block[16]{};
        block[15] = kind;
        size_t size = 16;
        require(CMAC_Init(mac, nullptr, 0, nullptr, nullptr) && CMAC_Update(mac, block, 16) &&
                (data.empty() || CMAC_Update(mac, data.data(), data.size())) && CMAC_Final(mac, out, &size));
    }
    void crypt(const Byte counter[16], View in, Byte* out) {
        int n = 0;
        require(EVP_EncryptInit_ex(stream, nullptr, nullptr, nullptr, counter) &&
                (in.empty() || EVP_EncryptUpdate(stream, out, &n, in.data(), int(in.size()))));
    }
    void next() {
        for (Byte& b : nonce)
            if (++b) break;
    }
};
Eax::Eax(View key) : state(std::make_unique<State>()) {
    state->key.assign(key.begin(), key.end());
    const bool large = key.size() == 32;
    require(state->stream && state->mac &&
            EVP_EncryptInit_ex(state->stream, large ? EVP_aes_256_ctr() : EVP_aes_128_ctr(), nullptr,
                               key.data(), nullptr) &&
            CMAC_Init(state->mac, key.data(), key.size(), large ? EVP_aes_256_cbc() : EVP_aes_128_cbc(),
                      nullptr));
}
Eax::~Eax() = default;
void Eax::seal(View header, View plain, Byte* out) {
    Byte n[16], h[16], c[16];
    state->omac(0, state->nonce, n);
    state->omac(1, header, h);
    state->crypt(n, plain, out);
    state->omac(2, {out, plain.size()}, c);
    for (size_t i = 0; i < 16; ++i)
        out[plain.size() + i] = n[i] ^ h[i] ^ c[i];
    state->next();
}
bool Eax::open(View header, View sealed, Byte* out) {
    if (sealed.size() < tagSize) return false;
    const View data = sealed.first(sealed.size() - tagSize);
    Byte n[16], h[16], c[16];
    state->omac(0, state->nonce, n);
    state->omac(1, header, h);
    state->omac(2, data, c);
    for (size_t i = 0; i < 16; ++i)
        c[i] ^= n[i] ^ h[i];
    if (CRYPTO_memcmp(c, sealed.data() + data.size(), 16)) return false;
    state->crypt(n, data, out);
    state->next();
    return true;
}

struct RsaKey::State {
    RSA* rsa = RSA_new();
    ~State() { RSA_free(rsa); }
};
RsaKey::RsaKey(int bits) : state(std::make_unique<State>()) {
    const Number e(BN_new());
    require(state->rsa && e && BN_set_word(e.get(), RSA_F4) &&
            RSA_generate_key_ex(state->rsa, bits, e.get(), nullptr));
}
RsaKey::~RsaKey() = default;
Bytes RsaKey::modulus() const {
    return padded(RSA_get0_n(state->rsa), size_t(RSA_size(state->rsa)));
}
Bytes RsaKey::exponent() const {
    return padded(RSA_get0_e(state->rsa), size_t(RSA_size(state->rsa)));
}
Bytes RsaKey::decrypt(View message) const {
    Bytes out(size_t(RSA_size(state->rsa)));
    const int n =
        RSA_private_decrypt(int(message.size()), message.data(), out.data(), state->rsa, RSA_PKCS1_PADDING);
    if (n < 0) throw Violation("The server sent a damaged key");
    out.resize(size_t(n));
    return out;
}
Bytes rsaEncrypt(View modulus, View exponent, View message) {
    std::unique_ptr<RSA, decltype(&RSA_free)> rsa(RSA_new(), RSA_free);
    require(rsa != nullptr);
    Number n = number(modulus), e = number(exponent);
    require(RSA_set0_key(rsa.get(), n.get(), e.get(), nullptr));
    n.release();
    e.release();
    Bytes out(size_t(RSA_size(rsa.get())));
    if (RSA_public_encrypt(int(message.size()), message.data(), out.data(), rsa.get(), RSA_PKCS1_PADDING) < 0)
        throw Violation("The server sent an unusable key");
    // The field on the wire is as long as the modulus was sent.
    out.insert(out.begin(), modulus.size() - std::min(modulus.size(), out.size()), 0);
    return out;
}
} // namespace slate
