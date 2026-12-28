#include "security.hpp"
#include <algorithm>
#include <iterator>

namespace slate {
namespace {
enum Type : std::uint32_t {
    Invalid = 0,
    Open = 1,
    VncAuth = 2,
    Ra2 = 5,
    Ra2Open = 6,
    TightAuth = 16,
    TlsAuth = 18,
    VeNCrypt = 19,
    Apple = 30,
    MsLogon2 = 113,
    Ra2Large = 129,
    Ra2LargeOpen = 130,
    Plain = 256,
    TlsOpen = 257,
    TlsVnc = 258,
    TlsPlain = 259,
    X509Open = 260,
    X509Vnc = 261,
    X509Plain = 262
};
const char* name(std::uint32_t type) {
    switch (type) {
    case Open:
        return "No password";
    case VncAuth:
    case TlsVnc:
    case X509Vnc:
        return "VNC password";
    case Ra2:
    case Ra2Large:
    case Ra2Open:
    case Ra2LargeOpen:
        return "RSA-AES";
    case TightAuth:
        return "TightVNC login";
    case Apple:
        return "Mac login";
    case MsLogon2:
        return "Windows login";
    case Plain:
    case TlsPlain:
    case X509Plain:
        return "User name and password";
    case TlsOpen:
    case X509Open:
        return "No password";
    }
    return "Unknown";
}

class Negotiation {
    Link& link;
    Reader& in;
    Guard& guard;
    Credentials& login;
    const std::string& host;
    const Protection protection;
    Session session;
    bool open = false; // No login at all.

    void send(const Packet& p) { link.write(p); }
    std::string reason() {
        const std::uint32_t n = in.u32();
        if (n > 4096) throw Violation("The server sent a reason that is too long");
        return in.text(n);
    }
    void need(bool user, bool password) {
        const bool missing = (user && login.user.empty()) || (password && login.password.empty());
        if (missing && !guard.credentials(login, user, password)) throw Closed("Cancelled");
    }
    void verify(const Proof& proof) {
        if (proof.pin.empty()) throw Violation("The server did not show its key");
        if (!guard.trust(proof)) throw Closed("Cancelled");
        session.verified = true;
    }
    void settle(bool encrypted) {
        if (!guard.enough(encrypted, session.verified)) throw Closed("Cancelled");
    }

    void version() {
        const std::string text = in.text(12);
        int major = 0, minor = 0;
        if (text.compare(0, 4, "RFB ") || text[7] != '.' || text.find_first_not_of("0123456789", 4) != 7 ||
            text.find_first_not_of("0123456789", 8) != 11)
            throw Violation("This is not a VNC server");
        major = std::stoi(text.substr(4, 3));
        minor = std::stoi(text.substr(8, 3));
        if (major < 3 || (major == 3 && minor < 3))
            throw Violation("This server's protocol version is too old");
        // Vendors announce versions of their own, such as 3.889 on a Mac and 5.0 from
        // RealVNC. All of them also speak 3.8. Anything odd below 3.7 means 3.3.
        session.minor = major > 3 || minor >= 8 ? 8 : minor == 7 ? 7 : 3;
        send(Packet().text(session.minor == 8   ? "RFB 003.008\n"
                           : session.minor == 7 ? "RFB 003.007\n"
                                                : "RFB 003.003\n"));
    }

    // Puts what this viewer prefers first. Types that are missing here are not supported.
    std::uint32_t choose(const std::vector<std::uint32_t>& offered, bool insideTls) {
        // Some encrypt the session and some only the login. Neither works inside TLS again.
        std::vector<std::uint32_t> order, secure, partly;
        const bool encrypt = protection != Protection::Off;
        const bool open = protection != Protection::Required || insideTls;
        const bool named = !login.user.empty();
        if (!insideTls) {
            secure = {VeNCrypt, TlsAuth, X509Open};
            if (named)
                secure.insert(secure.end(), {X509Plain, X509Vnc, TlsOpen, TlsPlain, TlsVnc});
            else
                secure.insert(secure.end(), {X509Vnc, X509Plain, TlsOpen, TlsVnc, TlsPlain});
            secure.insert(secure.end(), {Ra2Large, Ra2});
            partly = {Ra2LargeOpen, Ra2Open};
        }
        if (encrypt) order = secure;
        if (open) {
            order.push_back(Open);
            if (encrypt) order.insert(order.end(), partly.begin(), partly.end());
            if (named)
                order.insert(order.end(), {MsLogon2, Apple, VncAuth});
            else
                order.insert(order.end(), {VncAuth, MsLogon2, Apple});
            order.insert(order.end(), {TightAuth, Plain});
        }
        if (!encrypt) {
            // The last resort for a server that offers nothing else.
            order.insert(order.end(), partly.begin(), partly.end());
            order.insert(order.end(), secure.begin(), secure.end());
        }
        for (auto type : order)
            if (std::find(offered.begin(), offered.end(), type) != offered.end()) return type;
        if (protection == Protection::Required)
            throw Closed(
                "This server does not offer encryption. Change Encryption to Automatic to connect anyway");
        std::string list;
        for (auto type : offered)
            list += (list.empty() ? "" : ", ") + std::to_string(type);
        throw Closed("This server only offers logins that are not supported (types " + list + ")");
    }

    // Reads the list of security types and answers with one of them.
    std::uint32_t agree(bool insideTls) {
        if (session.minor < 7) {
            const std::uint32_t type = in.u32();
            if (type == Invalid) throw Denied(reason(), false);
            return choose({type}, insideTls);
        }
        const int count = in.u8();
        if (!count) throw Denied(reason(), false);
        const Byte* p = in.take(size_t(count));
        const std::uint32_t type = choose({p, p + count}, insideTls);
        send(Packet().u8(type));
        return type;
    }

    void vncPassword() {
        const Byte* p = in.take(16);
        std::array<Byte, 16> challenge;
        std::copy(p, p + 16, challenge.begin());
        need(false, true);
        const auto response = vncResponse(challenge.data(), login.password);
        link.write(response);
    }
    // A name and a password in the clear, inside TLS or not.
    void plainLogin() {
        need(true, true);
        Packet p;
        p.u32(std::uint32_t(login.user.size())).u32(std::uint32_t(login.password.size()));
        p.text(login.user).text(login.password);
        send(p);
        wipe(p);
    }
    void appleLogin() {
        const Byte* p = in.take(4);
        const Bytes generator(p, p + 2);
        const size_t size = size_t(p[2] << 8 | p[3]);
        if (size < 16 || size > 1024) throw Violation("The server sent an unusable key");
        Bytes prime, key;
        in.read(prime, size);
        in.read(key, size);
        need(true, true);
        link.write(slate::appleLogin(generator, prime, key, login.user, login.password));
    }
    void windowsLogin() {
        Bytes generator, prime, key;
        in.read(generator, 8);
        in.read(prime, 8);
        in.read(key, 8);
        need(true, true);
        link.write(slate::windowsLogin(generator, prime, key, login.user, login.password));
    }

    void rsaLogin(std::uint32_t type) {
        const bool large = type == Ra2Large || type == Ra2LargeOpen;
        const auto hash = large ? sha256 : sha1;
        const size_t keySize = large ? 32 : 16;
        auto field = [](std::uint32_t bits) { return Packet().u32(bits); };
        const std::uint32_t bits = in.u32();
        if (bits < 1024 || bits > 8192) throw Violation("The server sent an unusable key");
        Bytes modulus, exponent;
        in.read(modulus, (bits + 7) / 8);
        in.read(exponent, (bits + 7) / 8);
        const Packet serverBits = field(bits);
        Proof proof;
        proof.pin = base64(sha256({serverBits, modulus, exponent}));
        verify(proof);
        const bool loginOnly = type == Ra2Open || type == Ra2LargeOpen;
        settle(!loginOnly);

        const RsaKey mine(2048);
        const Bytes myModulus = mine.modulus(), myExponent = mine.exponent();
        const Packet myBits = field(2048);
        Bytes myRandom(keySize);
        randomize(myRandom);
        Packet p;
        p.bytes(myBits).bytes(myModulus).bytes(myExponent);
        const Bytes secret = rsaEncrypt(modulus, exponent, myRandom);
        p.u16(unsigned(secret.size())).bytes(secret);
        send(p);
        Bytes message;
        in.read(message, in.u16());
        Bytes serverRandom = mine.decrypt(message);
        if (serverRandom.size() != keySize) throw Violation("The server sent a damaged key");
        Bytes readKey = hash({myRandom, serverRandom}), writeKey = hash({serverRandom, myRandom});
        // The server may have gone on already.
        link.startSealed(View(readKey).first(keySize), View(writeKey).first(keySize), in.surrender());
        for (Bytes* used : {&myRandom, &serverRandom, &readKey, &writeKey})
            wipe(*used);
        // Both sides prove that nobody replaced the keys on the way.
        link.write(hash({myBits, myModulus, myExponent, serverBits, modulus, exponent}));
        const Bytes expected = hash({serverBits, modulus, exponent, myBits, myModulus, myExponent});
        in.read(message, expected.size());
        if (message != expected) throw Closed("Someone is interfering with this connection");
        const Byte kind = in.u8();
        if (kind != 1 && kind != 2) throw Violation("The server asked for an unknown login");
        need(kind == 1, true);
        const auto user = std::string_view(login.user).substr(0, kind == 1 ? 255 : 0),
                   pass = std::string_view(login.password).substr(0, 255);
        Packet answer;
        answer.u8(unsigned(user.size())).text(user).u8(unsigned(pass.size())).text(pass);
        send(answer);
        wipe(answer);
        if (loginOnly)
            link.stopSealed();
        else
            session.cipher = large ? "RSA-AES 256" : "RSA-AES 128";
    }

    void tightLogin() {
        session.extended = true;
        const std::uint32_t tunnels = in.u32();
        if (tunnels > 256) throw Violation("The server sent too many options");
        in.skip(tunnels * 16);
        if (tunnels) send(Packet().u32(0)); // No tunnel.
        const std::uint32_t count = in.u32();
        if (count > 256) throw Violation("The server sent too many options");
        std::vector<std::uint32_t> offered;
        for (std::uint32_t i = 0; i < count; ++i) {
            offered.push_back(in.u32());
            in.skip(12);
        }
        if (offered.empty()) {
            open = true;
            return;
        }
        constexpr std::uint32_t unixLogin = 129;
        for (std::uint32_t type : {std::uint32_t(Open), std::uint32_t(VncAuth), unixLogin}) {
            if (std::find(offered.begin(), offered.end(), type) == offered.end()) continue;
            send(Packet().u32(type));
            if (type == VncAuth) vncPassword();
            if (type == unixLogin) plainLogin();
            open = type == Open;
            return;
        }
        throw Closed("This server only offers logins that are not supported");
    }

    void encrypted(bool anonymous) {
        // The viewer speaks first in TLS. What is here already came from someone on the way,
        // and would otherwise count as part of the encrypted conversation.
        if (in.buffered()) throw Violation("The server sent something before the encryption started");
        link.startTls(anonymous, host);
        session.cipher = link.cipher();
        if (!anonymous) verify(link.proof());
    }
    void vencrypt() {
        const Byte *p = in.take(2), major = p[0], minor = p[1];
        if (major == 0 && minor < 2) throw Closed("This server's encryption is too old");
        send(Packet().u8(0).u8(2));
        if (in.u8()) throw Closed("The server turned down its own kind of encryption");
        std::vector<std::uint32_t> offered;
        for (int count = in.u8(); count > 0; --count)
            if (const std::uint32_t type = in.u32();
                type != VeNCrypt) // Inside itself, it could go on forever.
                offered.push_back(type);
        if (offered.empty()) throw Closed("The server offers no usable encryption");
        const std::uint32_t type = choose(offered, false);
        send(Packet().u32(type));
        if (type >= TlsOpen && type <= X509Plain) {
            if (!in.u8()) throw Closed("The server could not start encryption. Check its certificate");
            encrypted(type < X509Open);
        }
        signIn(type);
    }
    void signIn(std::uint32_t type) {
        session.method = name(type);
        switch (type) {
        case VeNCrypt:
            return vencrypt();
        case TlsAuth:
            encrypted(true);
            return signIn(agree(true));
        case Ra2:
        case Ra2Open:
        case Ra2Large:
        case Ra2LargeOpen:
            return rsaLogin(type);
        }
        settle(!session.cipher.empty());
        switch (type) {
        case Open:
        case TlsOpen:
        case X509Open:
            open = true;
            return;
        case VncAuth:
        case TlsVnc:
        case X509Vnc:
            return vncPassword();
        case Plain:
        case TlsPlain:
        case X509Plain:
            return plainLogin();
        case Apple:
            return appleLogin();
        case MsLogon2:
            return windowsLogin();
        case TightAuth:
            return tightLogin();
        }
    }

  public:
    Negotiation(Link& l, Reader& r, Guard& g, Credentials& c, const std::string& h, Protection p)
        : link(l), in(r), guard(g), login(c), host(h), protection(p) {}
    Session run() {
        version();
        signIn(agree(false));
        // Before 3.8, a server that asks for nothing also reports nothing.
        if (open && session.minor < 8) return session;
        const std::uint32_t result = in.u32();
        if (result) {
            std::string why = session.minor >= 8 ? reason() : "";
            if (why.empty())
                why = result == 2 ? "Too many failed attempts. Wait a moment before you try again"
                                  : "The server did not accept this login";
            throw Denied(why, result == 2);
        }
        return session;
    }
};
} // namespace

Session authenticate(Link& link, Reader& in, Guard& guard, Credentials& login, const std::string& host,
                     Protection protection) {
    return Negotiation(link, in, guard, login, host, protection).run();
}
} // namespace slate
