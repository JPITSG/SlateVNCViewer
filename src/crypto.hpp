#pragma once
#include "geometry.hpp"
#include <array>
#include <memory>
#include <string>

namespace slate {
void randomize(std::span<Byte>);
void wipe(void*, size_t);
// Empties a string or bytes. A short string keeps its contents even after a move, so
// this covers everything it has room for.
template <class T> void wipe(T& s) {
    s.resize(s.capacity());
    wipe(s.data(), s.size() * sizeof(*s.data()));
    s.clear();
}
Bytes sha1(std::initializer_list<View>);
Bytes sha256(std::initializer_list<View>);
std::string base64(View);

// The answer to a VNC Authentication challenge. Only eight characters count.
std::array<Byte, 16> vncResponse(const Byte challenge[16], const std::string& password);
// Saved connection files disguise passwords with a key that everyone knows.
std::string revealPassword(const std::string& hex);

// Name and password for a Mac, as Apple Remote Desktop encrypts them. The result
// is the ciphertext and then this side's public key.
Bytes appleLogin(View generator, View prime, View serverKey, const std::string& user,
                 const std::string& password);
// The same for UltraVNC's MS-Logon II, with the public key first.
Bytes windowsLogin(View generator, View prime, View serverKey, const std::string& user,
                   const std::string& password);

// AES in EAX mode with a counter as nonce, one direction of an RSA-AES connection.
class Eax {
    struct State;
    std::unique_ptr<State> state;

  public:
    explicit Eax(View key); // 16 or 32 bytes.
    ~Eax();
    static constexpr size_t tagSize = 16;
    void seal(View header, View plain, Byte* out);  // Adds the tag.
    bool open(View header, View sealed, Byte* out); // False if it was changed.
};
// This side's temporary key for RSA-AES.
class RsaKey {
    struct State;
    std::unique_ptr<State> state;

  public:
    explicit RsaKey(int bits);
    ~RsaKey();
    Bytes modulus() const;
    Bytes exponent() const; // As long as the modulus.
    Bytes decrypt(View) const;
};
Bytes rsaEncrypt(View modulus, View exponent, View message);
} // namespace slate
