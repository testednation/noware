// NoWare Secure Boot X.509/Authenticode verifier (v2.8.0) — clean-room
// DER parser, RSA/ECDSA verification, PKCS#7 SignedData, OVMF NVRAM
// sidecar. See secure_boot_x509.h / firmware_boot.h for the contract.
#include "noware/secure_boot_x509.h"
#include "noware/firmware_boot.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace noware::fwboot {
namespace {

// ------------------------------------------------------------ utilities
std::string LowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}
std::string HexOf(const uint8_t* p, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string o;
    o.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { o += k[p[i] >> 4]; o += k[p[i] & 15]; }
    return o;
}
std::string HexOf(const std::vector<uint8_t>& v) { return HexOf(v.data(), v.size()); }

// ------------------------------------------------------------ SHA-1/2
struct Sha1 {
    uint32_t h[5] = {0x67452301,0xEFCDAB89,0x98BADCFE,0x10325476,0xC3D2E1F0};
    static uint32_t Rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
    void Block(const uint8_t* p) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) |
                   ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
        for (int i = 16; i < 80; ++i) w[i] = Rol(w[i-3]^w[i-8]^w[i-14]^w[i-16], 1);
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }
            uint32_t t = Rol(a,5) + f + e + k + w[i];
            e=d; d=c; c=Rol(b,30); b=a; a=t;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e;
    }
    void Digest(const uint8_t* data, size_t len, uint8_t out[20]) {
        size_t off = 0;
        while (off + 64 <= len) { Block(data + off); off += 64; }
        uint8_t tail[128]{};
        size_t rem = len - off;
        if (rem) std::memcpy(tail, data + off, rem);
        tail[rem] = 0x80;
        size_t tl = rem < 56 ? 64 : 128;
        uint64_t bits = (uint64_t)len * 8;
        for (int i = 0; i < 8; ++i) tail[tl-1-i] = (uint8_t)(bits >> (8*i));
        Block(tail);
        if (tl == 128) Block(tail + 64);
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 4; ++j) out[i*4+j] = (uint8_t)(h[i] >> (24-8*j));
    }
};

struct Sha512 {
    uint64_t h[8];
    bool is384;
    explicit Sha512(bool is384_ = false) : is384(is384_) {
        if (is384) {
            uint64_t v[8] = {0xcbbb9d5dc1059ed8ULL,0x629a292a367cd507ULL,
                             0x9159015a3070dd17ULL,0x152fecd8f70e5939ULL,
                             0x67332667ffc00b31ULL,0x8eb44a8768581511ULL,
                             0xdb0c2e0d64f98fa7ULL,0x47b5481dbefa4fa4ULL};
            std::memcpy(h, v, sizeof h);
        } else {
            uint64_t v[8] = {0x6a09e667f3bcc908ULL,0xbb67ae8584caa73bULL,
                             0x3c6ef372fe94f82bULL,0xa54ff53a5f1d36f1ULL,
                             0x510e527fade682d1ULL,0x9b05688c2b3e6c1fULL,
                             0x1f83d9abfb41bd6bULL,0x5be0cd19137e2179ULL};
            std::memcpy(h, v, sizeof h);
        }
    }
    static uint64_t Ror(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
    void Block(const uint8_t* p) {
        static const uint64_t k[80] = {
            0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,
            0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
            0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,
            0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
            0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
            0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
            0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,
            0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
            0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,
            0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
            0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,
            0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
            0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,
            0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
            0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
            0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
            0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,
            0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
            0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,
            0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL};
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            uint64_t v = 0;
            for (int j = 0; j < 8; ++j) v = (v << 8) | p[i*8+j];
            w[i] = v;
        }
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = Ror(w[i-15],1) ^ Ror(w[i-15],8) ^ (w[i-15] >> 7);
            uint64_t s1 = Ror(w[i-2],19) ^ Ror(w[i-2],61) ^ (w[i-2] >> 6);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint64_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 80; ++i) {
            uint64_t S1 = Ror(e,14) ^ Ror(e,18) ^ Ror(e,41);
            uint64_t ch = (e & f) ^ (~e & g);
            uint64_t t1 = hh + S1 + ch + k[i] + w[i];
            uint64_t S0 = Ror(a,28) ^ Ror(a,34) ^ Ror(a,39);
            uint64_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t t2 = S0 + mj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    std::vector<uint8_t> Digest(const uint8_t* data, size_t len) {
        size_t off = 0;
        while (off + 128 <= len) { Block(data + off); off += 128; }
        uint8_t tail[256]{};
        size_t rem = len - off;
        if (rem) std::memcpy(tail, data + off, rem);
        tail[rem] = 0x80;
        size_t tl = rem < 112 ? 128 : 256;
        uint64_t bits = (uint64_t)len * 8;
        for (int i = 0; i < 8; ++i) tail[tl-1-i] = (uint8_t)(bits >> (8*i));
        Block(tail);
        if (tl == 256) Block(tail + 128);
        std::vector<uint8_t> out;
        size_t words = is384 ? 6 : 8;
        for (size_t i = 0; i < words; ++i)
            for (int j = 0; j < 8; ++j) out.push_back((uint8_t)(h[i] >> (56-8*j)));
        return out;
    }
};

// Hash bytes by algorithm name: sha1/sha256/sha384/sha512.
std::vector<uint8_t> HashBytes(const std::string& alg, const uint8_t* data,
                               size_t len) {
    static const uint8_t dummy = 0;
    if (!data) { data = &dummy; len = 0; }
    if (alg == "sha1") {
        Sha1 s; uint8_t out[20]; s.Digest(data, len, out);
        return std::vector<uint8_t>(out, out + 20);
    }
    if (alg == "sha384") { Sha512 s(true); return s.Digest(data, len); }
    if (alg == "sha512") { Sha512 s(false); return s.Digest(data, len); }
    // sha256 via the shared hex implementation
    std::string hex = Sha256Hex(data, len);
    std::vector<uint8_t> out(32);
    for (int i = 0; i < 32; ++i)
        out[i] = (uint8_t)std::stoi(hex.substr(i*2, 2), nullptr, 16);
    return out;
}
std::vector<uint8_t> HashBytes(const std::string& alg,
                               const std::vector<uint8_t>& v) {
    return HashBytes(alg, v.data(), v.size());
}
std::string DigestAlgFromOid(const std::string& oid) {
    if (oid == "1.3.14.3.2.26") return "sha1";
    if (oid == "2.16.840.1.101.3.4.2.1") return "sha256";
    if (oid == "2.16.840.1.101.3.4.2.2") return "sha384";
    if (oid == "2.16.840.1.101.3.4.2.3") return "sha512";
    return "";
}

// ------------------------------------------------------------ DER
struct Node {
    uint8_t tag = 0;          // full identifier octet (single-byte tags only)
    size_t start = 0;         // offset of identifier
    size_t content = 0;       // offset of content
    size_t len = 0;           // content length
    size_t total = 0;         // identifier+length+content
    bool constructed = false;
    int tag_num = 0;
    int cls = 0;              // 0 universal, 2 context
};
bool ReadNode(const std::vector<uint8_t>& buf, size_t off, size_t end,
              Node* out) {
    if (off + 2 > end || end > buf.size()) return false;
    Node n;
    n.start = off;
    n.tag = buf[off];
    n.cls = n.tag >> 6;
    n.constructed = (n.tag & 0x20) != 0;
    n.tag_num = n.tag & 0x1F;
    if (n.tag_num == 0x1F) return false; // multi-byte tags: not in X.509/PKCS7 here
    size_t p = off + 1;
    uint8_t lb = buf[p++];
    size_t len = 0;
    if (lb & 0x80) {
        int nb = lb & 0x7F;
        if (nb == 0 || nb > 4 || p + (size_t)nb > end) return false; // no indefinite
        for (int i = 0; i < nb; ++i) len = (len << 8) | buf[p++];
    } else {
        len = lb;
    }
    if (p + len > end) return false;
    n.content = p;
    n.len = len;
    n.total = (p - off) + len;
    *out = n;
    return true;
}
std::vector<Node> Children(const std::vector<uint8_t>& buf, const Node& parent) {
    std::vector<Node> out;
    size_t off = parent.content, end = parent.content + parent.len;
    while (off < end) {
        Node c;
        if (!ReadNode(buf, off, end, &c)) return {};
        out.push_back(c);
        off += c.total;
    }
    if (off != end) return {};
    return out;
}
std::vector<uint8_t> Slice(const std::vector<uint8_t>& buf, size_t off, size_t len) {
    if (off + len > buf.size()) return {};
    return std::vector<uint8_t>(buf.begin() + off, buf.begin() + off + len);
}
std::vector<uint8_t> RawOf(const std::vector<uint8_t>& buf, const Node& n) {
    return Slice(buf, n.start, n.total);
}
std::vector<uint8_t> ContentOf(const std::vector<uint8_t>& buf, const Node& n) {
    return Slice(buf, n.content, n.len);
}
std::string OidString(const std::vector<uint8_t>& buf, const Node& n) {
    if (n.tag != 0x06 || n.len == 0) return "";
    const uint8_t* p = buf.data() + n.content;
    std::string o = std::to_string(p[0] / 40) + "." + std::to_string(p[0] % 40);
    uint64_t v = 0;
    for (size_t i = 1; i < n.len; ++i) {
        v = (v << 7) | (p[i] & 0x7F);
        if (!(p[i] & 0x80)) { o += "." + std::to_string(v); v = 0; }
    }
    return o;
}
std::string AlgOid(const std::vector<uint8_t>& buf, const Node& alg_seq) {
    auto ch = Children(buf, alg_seq);
    if (ch.empty()) return "";
    return OidString(buf, ch[0]);
}
// BIT STRING content minus the unused-bits byte.
std::vector<uint8_t> BitStringBytes(const std::vector<uint8_t>& buf, const Node& n) {
    if (n.tag != 0x03 || n.len < 1) return {};
    return Slice(buf, n.content + 1, n.len - 1);
}
std::string StringValue(const std::vector<uint8_t>& buf, const Node& n) {
    auto c = ContentOf(buf, n);
    if (n.tag == 0x1E) { // BMPString UTF-16BE -> ASCII best effort
        std::string o;
        for (size_t i = 1; i < c.size(); i += 2) o += (char)c[i];
        return o;
    }
    return std::string(c.begin(), c.end());
}
// RDNSequence -> CN (first commonName), else first value.
std::string NameCn(const std::vector<uint8_t>& buf, const Node& name) {
    std::string first;
    for (auto& rdn : Children(buf, name)) {
        for (auto& atv : Children(buf, rdn)) {
            auto parts = Children(buf, atv);
            if (parts.size() != 2) continue;
            std::string oid = OidString(buf, parts[0]);
            std::string val = StringValue(buf, parts[1]);
            if (first.empty()) first = val;
            if (oid == "2.5.4.3") return val;
        }
    }
    return first;
}
int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + doe - 719468;
}
bool ParseAsn1Time(const std::vector<uint8_t>& buf, const Node& n, int64_t* out) {
    std::string s = StringValue(buf, n);
    auto digits = [&](size_t pos, size_t count, int* v) {
        if (pos + count > s.size()) return false;
        *v = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!std::isdigit((unsigned char)s[pos+i])) return false;
            *v = *v * 10 + (s[pos+i] - '0');
        }
        return true;
    };
    int year, mon, day, hh, mm, ss;
    size_t p = 0;
    if (n.tag == 0x17) { // UTCTime YYMMDDHHMMSSZ
        if (!digits(0, 2, &year)) return false;
        year += year < 50 ? 2000 : 1900;
        p = 2;
    } else if (n.tag == 0x18) { // GeneralizedTime YYYYMMDDHHMMSSZ
        if (!digits(0, 4, &year)) return false;
        p = 4;
    } else return false;
    if (!digits(p, 2, &mon) || !digits(p+2, 2, &day) ||
        !digits(p+4, 2, &hh) || !digits(p+6, 2, &mm)) return false;
    ss = 0;
    if (p + 10 < s.size() && std::isdigit((unsigned char)s[p+8]))
        digits(p+8, 2, &ss);
    // Offsets other than Z are rare in certs; treat trailing zone as UTC
    // only when Z/absent (documented simplification, validity is coarse).
    *out = DaysFromCivil(year, mon, day) * 86400 + hh * 3600 + mm * 60 + ss;
    return true;
}
std::string SigAlgName(const std::string& oid, std::string* digest,
                       std::string* scheme) {
    struct Row { const char* oid; const char* name; const char* dig; const char* sch; };
    static const Row rows[] = {
        {"1.2.840.113549.1.1.5",  "sha1WithRSAEncryption",   "sha1",   "rsa"},
        {"1.2.840.113549.1.1.11", "sha256WithRSAEncryption", "sha256", "rsa"},
        {"1.2.840.113549.1.1.12", "sha384WithRSAEncryption", "sha384", "rsa"},
        {"1.2.840.113549.1.1.13", "sha512WithRSAEncryption", "sha512", "rsa"},
        {"1.2.840.113549.1.1.10", "RSASSA-PSS",              "",       "pss"},
        {"1.2.840.10045.4.1",     "ecdsa-with-SHA1",         "sha1",   "ecdsa"},
        {"1.2.840.10045.4.3.2",   "ecdsa-with-SHA256",       "sha256", "ecdsa"},
        {"1.2.840.10045.4.3.3",   "ecdsa-with-SHA384",       "sha384", "ecdsa"},
        {"1.2.840.10045.4.3.4",   "ecdsa-with-SHA512",       "sha512", "ecdsa"},
        {"1.3.101.112",           "Ed25519",                 "",       "ed25519"},
    };
    for (auto& r : rows) if (oid == r.oid) {
        if (digest) *digest = r.dig;
        if (scheme) *scheme = r.sch;
        return r.name;
    }
    if (digest) *digest = "";
    if (scheme) *scheme = "";
    return "unknown(" + oid + ")";
}

} // namespace

namespace {

// ------------------------------------------------------------ bignum
// Minimal non-negative bignum (little-endian 32-bit limbs) for RSA
// public-exponent verification and ECDSA P-256/P-384 verification.
struct Big {
    std::vector<uint32_t> w; // no trailing zero limbs; empty == 0
    void Trim() { while (!w.empty() && w.back() == 0) w.pop_back(); }
    bool IsZero() const { return w.empty(); }
    bool IsOne() const { return w.size() == 1 && w[0] == 1; }
    bool IsOdd() const { return !w.empty() && (w[0] & 1); }
    int BitLen() const {
        if (w.empty()) return 0;
        int n = (int)(w.size() - 1) * 32;
        uint32_t top = w.back();
        while (top) { ++n; top >>= 1; }
        return n;
    }
    bool Bit(int i) const {
        size_t limb = (size_t)i / 32;
        return limb < w.size() && ((w[limb] >> (i % 32)) & 1);
    }
    static Big FromBytes(const uint8_t* p, size_t n) {
        Big b;
        b.w.assign((n + 3) / 4, 0);
        for (size_t i = 0; i < n; ++i) {
            size_t from_end = n - 1 - i;
            b.w[from_end / 4] |= (uint32_t)p[i] << (8 * (from_end % 4));
        }
        b.Trim();
        return b;
    }
    static Big FromBytes(const std::vector<uint8_t>& v) {
        return FromBytes(v.data(), v.size());
    }
    static Big FromU64(uint64_t v) {
        Big b;
        if (v) { b.w.push_back((uint32_t)v); if (v >> 32) b.w.push_back((uint32_t)(v >> 32)); }
        return b;
    }
    std::vector<uint8_t> ToBytes(size_t n) const {
        std::vector<uint8_t> out(n, 0);
        for (size_t i = 0; i < n; ++i) {
            size_t from_end = n - 1 - i;
            size_t limb = from_end / 4;
            if (limb < w.size())
                out[i] = (uint8_t)(w[limb] >> (8 * (from_end % 4)));
        }
        return out;
    }
};
int Cmp(const Big& a, const Big& b) {
    if (a.w.size() != b.w.size()) return a.w.size() < b.w.size() ? -1 : 1;
    for (size_t i = a.w.size(); i-- > 0;)
        if (a.w[i] != b.w[i]) return a.w[i] < b.w[i] ? -1 : 1;
    return 0;
}
Big Add(const Big& a, const Big& b) {
    Big r;
    r.w.assign(std::max(a.w.size(), b.w.size()) + 1, 0);
    uint64_t carry = 0;
    for (size_t i = 0; i < r.w.size(); ++i) {
        uint64_t s = carry + (i < a.w.size() ? a.w[i] : 0) +
                     (i < b.w.size() ? b.w[i] : 0);
        r.w[i] = (uint32_t)s;
        carry = s >> 32;
    }
    r.Trim();
    return r;
}
// Requires a >= b.
Big Sub(const Big& a, const Big& b) {
    Big r;
    r.w.assign(a.w.size(), 0);
    int64_t borrow = 0;
    for (size_t i = 0; i < a.w.size(); ++i) {
        int64_t d = (int64_t)a.w[i] - borrow - (i < b.w.size() ? b.w[i] : 0);
        if (d < 0) { d += 1LL << 32; borrow = 1; } else borrow = 0;
        r.w[i] = (uint32_t)d;
    }
    r.Trim();
    return r;
}
Big Mul(const Big& a, const Big& b) {
    if (a.IsZero() || b.IsZero()) return Big{};
    Big r;
    r.w.assign(a.w.size() + b.w.size(), 0);
    for (size_t i = 0; i < a.w.size(); ++i) {
        uint64_t carry = 0;
        for (size_t j = 0; j < b.w.size(); ++j) {
            uint64_t cur = r.w[i+j] + (uint64_t)a.w[i] * b.w[j] + carry;
            r.w[i+j] = (uint32_t)cur;
            carry = cur >> 32;
        }
        r.w[i + b.w.size()] = (uint32_t)carry;
    }
    r.Trim();
    return r;
}
// a mod m by binary long division (sizes here are <= 8192 bits).
Big Mod(const Big& a, const Big& m) {
    if (Cmp(a, m) < 0) return a;
    Big r;
    for (int i = a.BitLen() - 1; i >= 0; --i) {
        // r = r*2 + bit
        uint32_t carry = a.Bit(i) ? 1 : 0;
        for (size_t j = 0; j < r.w.size(); ++j) {
            uint32_t next = r.w[j] >> 31;
            r.w[j] = (r.w[j] << 1) | carry;
            carry = next;
        }
        if (carry) r.w.push_back(carry);
        if (Cmp(r, m) >= 0) r = Sub(r, m);
    }
    r.Trim();
    return r;
}
Big ModMul(const Big& a, const Big& b, const Big& m) { return Mod(Mul(a, b), m); }
Big ModPow(Big base, const Big& exp, const Big& m) {
    Big result = Big::FromU64(1);
    base = Mod(base, m);
    for (int i = exp.BitLen() - 1; i >= 0; --i) {
        result = ModMul(result, result, m);
        if (exp.Bit(i)) result = ModMul(result, base, m);
    }
    return result;
}
Big ModAdd(const Big& a, const Big& b, const Big& m) {
    Big s = Add(a, b);
    if (Cmp(s, m) >= 0) s = Sub(s, m);
    return s;
}
Big ModSub(const Big& a, const Big& b, const Big& m) {
    if (Cmp(a, b) >= 0) return Sub(a, b);
    return Sub(Add(a, m), b);
}
// Inverse modulo prime p via Fermat (p prime, a != 0).
Big ModInvPrime(const Big& a, const Big& p) {
    Big exp = Sub(p, Big::FromU64(2));
    return ModPow(a, exp, p);
}

// RSA PKCS#1 v1.5 verify: signature over DigestInfo(digest_alg, hash).
bool RsaVerify(const std::vector<uint8_t>& modulus,
               const std::vector<uint8_t>& exponent,
               const std::vector<uint8_t>& signature,
               const std::string& digest_alg,
               const std::vector<uint8_t>& hash) {
    Big n = Big::FromBytes(modulus);
    Big e = Big::FromBytes(exponent);
    Big s = Big::FromBytes(signature);
    if (n.IsZero() || Cmp(s, n) >= 0) return false;
    size_t k = (size_t)(n.BitLen() + 7) / 8;
    if (signature.size() != k) return false;
    std::vector<uint8_t> em = ModPow(s, e, n).ToBytes(k);
    static const std::vector<std::pair<std::string, std::vector<uint8_t>>> kPrefix = {
        {"sha1",   {0x30,0x21,0x30,0x09,0x06,0x05,0x2b,0x0e,0x03,0x02,0x1a,0x05,0x00,0x04,0x10}},
        {"sha256", {0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20}},
        {"sha384", {0x30,0x41,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x02,0x05,0x00,0x04,0x30}},
        {"sha512", {0x30,0x51,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x03,0x05,0x00,0x04,0x40}},
    };
    const std::vector<uint8_t>* prefix = nullptr;
    for (auto& row : kPrefix) if (row.first == digest_alg) prefix = &row.second;
    if (!prefix || k < prefix->size() + hash.size() + 11) return false;
    if (em[0] != 0x00 || em[1] != 0x01) return false;
    size_t i = 2;
    while (i < k && em[i] == 0xFF) ++i;
    if (i < 10 || i >= k || em[i] != 0x00) return false;
    ++i;
    if (k - i != prefix->size() + hash.size()) return false;
    return std::memcmp(em.data() + i, prefix->data(), prefix->size()) == 0 &&
           std::memcmp(em.data() + i + prefix->size(), hash.data(),
                       hash.size()) == 0;
}

// ECDSA over P-256 / P-384 (affine, Fermat inverses).
struct Curve {
    Big p, a, b, gx, gy, n;
    int bits;
};
Big BigFromHex(const char* hex) {
    std::vector<uint8_t> bytes;
    for (size_t i = 0; hex[i] && hex[i+1]; i += 2)
        bytes.push_back((uint8_t)std::stoi(std::string(hex + i, 2), nullptr, 16));
    return Big::FromBytes(bytes);
}
bool GetCurve(const std::string& name, Curve* c) {
    if (name == "P-256") {
        c->p = BigFromHex("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
        c->a = Sub(c->p, Big::FromU64(3));
        c->b = BigFromHex("5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b");
        c->gx = BigFromHex("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
        c->gy = BigFromHex("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
        c->n = BigFromHex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
        c->bits = 256;
        return true;
    }
    if (name == "P-384") {
        c->p = BigFromHex("fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff");
        c->a = Sub(c->p, Big::FromU64(3));
        c->b = BigFromHex("b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef");
        c->gx = BigFromHex("aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7");
        c->gy = BigFromHex("3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f");
        c->n = BigFromHex("ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973");
        c->bits = 384;
        return true;
    }
    return false;
}
struct EcPoint { Big x, y; bool infinity = true; };
// Jacobian coordinates (X,Y,Z) = (x/z^2, y/z^3): one modular inverse
// per scalar multiplication instead of one per point addition.
struct JacPoint { Big x, y, z; bool infinity = true; };
JacPoint JacDouble(const Curve& c, const JacPoint& P) {
    if (P.infinity || P.y.IsZero()) return JacPoint{};
    Big y2 = ModMul(P.y, P.y, c.p);
    Big s = ModMul(Big::FromU64(4), ModMul(P.x, y2, c.p), c.p);
    Big z2 = ModMul(P.z, P.z, c.p);
    Big z4 = ModMul(z2, z2, c.p);
    Big m = ModAdd(ModMul(Big::FromU64(3), ModMul(P.x, P.x, c.p), c.p),
                   ModMul(c.a, z4, c.p), c.p);
    JacPoint R;
    R.infinity = false;
    R.x = ModSub(ModMul(m, m, c.p), ModAdd(s, s, c.p), c.p);
    Big y4 = ModMul(y2, y2, c.p);
    R.y = ModSub(ModMul(m, ModSub(s, R.x, c.p), c.p),
                 ModMul(Big::FromU64(8), y4, c.p), c.p);
    R.z = ModMul(ModAdd(P.y, P.y, c.p), P.z, c.p);
    return R;
}
JacPoint JacAdd(const Curve& c, const JacPoint& P, const JacPoint& Q) {
    if (P.infinity) return Q;
    if (Q.infinity) return P;
    Big z1z1 = ModMul(P.z, P.z, c.p);
    Big z2z2 = ModMul(Q.z, Q.z, c.p);
    Big u1 = ModMul(P.x, z2z2, c.p);
    Big u2 = ModMul(Q.x, z1z1, c.p);
    Big s1 = ModMul(ModMul(P.y, Q.z, c.p), z2z2, c.p);
    Big s2 = ModMul(ModMul(Q.y, P.z, c.p), z1z1, c.p);
    if (Cmp(u1, u2) == 0) {
        if (Cmp(s1, s2) != 0) return JacPoint{};
        return JacDouble(c, P);
    }
    Big h = ModSub(u2, u1, c.p);
    Big r = ModSub(s2, s1, c.p);
    Big h2 = ModMul(h, h, c.p);
    Big h3 = ModMul(h2, h, c.p);
    JacPoint R;
    R.infinity = false;
    R.x = ModSub(ModSub(ModMul(r, r, c.p), h3, c.p),
                 ModMul(Big::FromU64(2), ModMul(u1, h2, c.p), c.p), c.p);
    R.y = ModSub(ModMul(r, ModSub(ModMul(u1, h2, c.p), R.x, c.p), c.p),
                 ModMul(s1, h3, c.p), c.p);
    R.z = ModMul(ModMul(h, P.z, c.p), Q.z, c.p);
    return R;
}
EcPoint EcMul(const Curve& c, const Big& k, const EcPoint& P) {
    JacPoint base;
    base.infinity = false;
    base.x = P.x; base.y = P.y; base.z = Big::FromU64(1);
    JacPoint R;
    for (int i = k.BitLen() - 1; i >= 0; --i) {
        R = JacDouble(c, R);
        if (k.Bit(i)) R = JacAdd(c, R, base);
    }
    EcPoint out;
    if (R.infinity) return out;
    Big zinv = ModInvPrime(R.z, c.p);
    Big zinv2 = ModMul(zinv, zinv, c.p);
    out.infinity = false;
    out.x = ModMul(R.x, zinv2, c.p);
    out.y = ModMul(R.y, ModMul(zinv2, zinv, c.p), c.p);
    return out;
}
EcPoint EcAdd(const Curve& c, const EcPoint& P, const EcPoint& Q) {
    if (P.infinity) return Q;
    if (Q.infinity) return P;
    JacPoint a, b;
    a.infinity = b.infinity = false;
    a.x = P.x; a.y = P.y; a.z = Big::FromU64(1);
    b.x = Q.x; b.y = Q.y; b.z = Big::FromU64(1);
    JacPoint R = JacAdd(c, a, b);
    EcPoint out;
    if (R.infinity) return out;
    Big zinv = ModInvPrime(R.z, c.p);
    Big zinv2 = ModMul(zinv, zinv, c.p);
    out.infinity = false;
    out.x = ModMul(R.x, zinv2, c.p);
    out.y = ModMul(R.y, ModMul(zinv2, zinv, c.p), c.p);
    return out;
}
bool EcdsaVerify(const std::string& curve_name,
                 const std::vector<uint8_t>& pub_point,
                 const std::vector<uint8_t>& signature_der,
                 const std::vector<uint8_t>& hash) {
    Curve c;
    if (!GetCurve(curve_name, &c)) return false;
    size_t coord = (size_t)c.bits / 8;
    if (pub_point.size() != 1 + 2 * coord || pub_point[0] != 0x04) return false;
    EcPoint Q;
    Q.infinity = false;
    Q.x = Big::FromBytes(pub_point.data() + 1, coord);
    Q.y = Big::FromBytes(pub_point.data() + 1 + coord, coord);
    if (Cmp(Q.x, c.p) >= 0 || Cmp(Q.y, c.p) >= 0) return false;
    // On-curve check: y^2 == x^3 + a x + b (mod p)
    Big lhs = ModMul(Q.y, Q.y, c.p);
    Big rhs = ModAdd(ModAdd(ModMul(ModMul(Q.x, Q.x, c.p), Q.x, c.p),
                            ModMul(c.a, Q.x, c.p), c.p), c.b, c.p);
    if (Cmp(lhs, rhs) != 0) return false;
    Node seq;
    if (!ReadNode(signature_der, 0, signature_der.size(), &seq) ||
        seq.tag != 0x30) return false;
    auto parts = Children(signature_der, seq);
    if (parts.size() != 2) return false;
    Big r = Big::FromBytes(ContentOf(signature_der, parts[0]));
    Big s = Big::FromBytes(ContentOf(signature_der, parts[1]));
    if (r.IsZero() || s.IsZero() || Cmp(r, c.n) >= 0 || Cmp(s, c.n) >= 0)
        return false;
    // e = leftmost bits of hash
    Big e = Big::FromBytes(hash);
    if ((int)hash.size() * 8 > c.bits) {
        int shift = (int)hash.size() * 8 - c.bits;
        std::vector<uint8_t> hb = hash;
        // shift right by `shift` bits (only whole-byte case needed here:
        // sha512 with P-384)
        if (shift % 8 == 0) hb.resize(hb.size() - shift / 8);
        e = Big::FromBytes(hb);
    }
    Big w = ModInvPrime(s, c.n);
    Big u1 = ModMul(e, w, c.n);
    Big u2 = ModMul(r, w, c.n);
    EcPoint G; G.infinity = false; G.x = c.gx; G.y = c.gy;
    EcPoint P = EcAdd(c, EcMul(c, u1, G), EcMul(c, u2, Q));
    if (P.infinity) return false;
    return Cmp(Mod(P.x, c.n), r) == 0;
}

// ------------------------------------------------------------ cert core
struct CertCore {
    X509CertInfo info;
    std::vector<uint8_t> tbs_raw;
    std::vector<uint8_t> issuer_raw;
    std::vector<uint8_t> subject_raw;
    std::vector<uint8_t> signature;
    std::string sig_digest, sig_scheme;
    // public key
    std::string key_scheme; // rsa / ecdsa
    std::vector<uint8_t> rsa_modulus, rsa_exponent;
    std::string ec_curve;
    std::vector<uint8_t> ec_point;
};
bool ParseCertCore(const std::vector<uint8_t>& der, CertCore* out) {
    out->info.der = der;
    out->info.sha256 = Sha256Hex(der);
    out->info.sha1 = Sha1Hex(der);
    Node root;
    if (!ReadNode(der, 0, der.size(), &root) || root.tag != 0x30 ||
        root.total != der.size()) {
        out->info.error = "not a DER certificate (outer SEQUENCE)";
        return false;
    }
    auto top = Children(der, root);
    if (top.size() != 3 || top[0].tag != 0x30) {
        out->info.error = "certificate must have tbs/alg/signature";
        return false;
    }
    out->tbs_raw = RawOf(der, top[0]);
    std::string sig_oid = AlgOid(der, top[1]);
    out->info.sig_alg = SigAlgName(sig_oid, &out->sig_digest, &out->sig_scheme);
    out->signature = BitStringBytes(der, top[2]);
    auto tbs = Children(der, top[0]);
    size_t i = 0;
    if (i < tbs.size() && tbs[i].cls == 2 && tbs[i].tag_num == 0) ++i; // version
    if (tbs.size() < i + 6) { out->info.error = "tbsCertificate too short"; return false; }
    out->info.serial_hex = HexOf(ContentOf(der, tbs[i]));
    // tbs[i+1] = signature alg, i+2 issuer, i+3 validity, i+4 subject, i+5 spki
    out->issuer_raw = RawOf(der, tbs[i+2]);
    out->subject_raw = RawOf(der, tbs[i+4]);
    out->info.issuer_cn = NameCn(der, tbs[i+2]);
    out->info.subject_cn = NameCn(der, tbs[i+4]);
    out->info.self_signed = out->issuer_raw == out->subject_raw;
    auto validity = Children(der, tbs[i+3]);
    if (validity.size() != 2 ||
        !ParseAsn1Time(der, validity[0], &out->info.not_before) ||
        !ParseAsn1Time(der, validity[1], &out->info.not_after)) {
        out->info.error = "bad validity period";
        return false;
    }
    auto spki = Children(der, tbs[i+5]);
    if (spki.size() != 2) { out->info.error = "bad subjectPublicKeyInfo"; return false; }
    std::string key_oid = AlgOid(der, spki[0]);
    std::vector<uint8_t> key_bytes = BitStringBytes(der, spki[1]);
    if (key_oid == "1.2.840.113549.1.1.1") { // rsaEncryption
        Node seq;
        if (!ReadNode(key_bytes, 0, key_bytes.size(), &seq)) {
            out->info.error = "bad RSA public key";
            return false;
        }
        auto parts = Children(key_bytes, seq);
        if (parts.size() != 2) { out->info.error = "bad RSA public key"; return false; }
        out->rsa_modulus = ContentOf(key_bytes, parts[0]);
        out->rsa_exponent = ContentOf(key_bytes, parts[1]);
        while (out->rsa_modulus.size() > 1 && out->rsa_modulus[0] == 0)
            out->rsa_modulus.erase(out->rsa_modulus.begin());
        out->key_scheme = "rsa";
        out->info.key_alg = "RSA-" +
            std::to_string(Big::FromBytes(out->rsa_modulus).BitLen());
    } else if (key_oid == "1.2.840.10045.2.1") { // ecPublicKey
        auto alg_parts = Children(der, spki[0]);
        std::string curve_oid = alg_parts.size() > 1
            ? OidString(der, alg_parts[1]) : "";
        if (curve_oid == "1.2.840.10045.3.1.7") out->ec_curve = "P-256";
        else if (curve_oid == "1.3.132.0.34") out->ec_curve = "P-384";
        else if (curve_oid == "1.3.132.0.35") out->ec_curve = "P-521";
        else out->ec_curve = "unknown(" + curve_oid + ")";
        out->ec_point = key_bytes;
        out->key_scheme = "ecdsa";
        out->info.key_alg = "EC-" + out->ec_curve;
    } else {
        out->key_scheme = "unknown";
        out->info.key_alg = "unknown(" + key_oid + ")";
    }
    // Extensions: [3] EXPLICIT SEQUENCE OF SEQUENCE {oid, [bool], OCTET}
    for (size_t j = i + 6; j < tbs.size(); ++j) {
        if (tbs[j].cls != 2 || tbs[j].tag_num != 3) continue;
        auto wrapped = Children(der, tbs[j]);
        if (wrapped.empty()) continue;
        for (auto& ext : Children(der, wrapped[0])) {
            auto parts = Children(der, ext);
            if (parts.size() < 2) continue;
            if (OidString(der, parts[0]) != "2.5.29.19") continue; // basicConstraints
            auto value = ContentOf(der, parts.back());
            Node bc;
            if (ReadNode(value, 0, value.size(), &bc)) {
                for (auto& field : Children(value, bc)) {
                    if (field.tag == 0x01) { // BOOLEAN cA
                        auto v = ContentOf(value, field);
                        out->info.is_ca = !v.empty() && v[0] != 0;
                    }
                }
            }
        }
    }
    out->info.parsed = true;
    return true;
}
bool VerifyWithKey(const CertCore& signer_key_cert,
                   const std::string& scheme, const std::string& digest_alg,
                   const std::vector<uint8_t>& signed_bytes,
                   const std::vector<uint8_t>& signature,
                   std::string* why) {
    if (digest_alg.empty()) {
        if (why) *why = "unsupported signature algorithm";
        return false;
    }
    std::vector<uint8_t> hash = HashBytes(digest_alg, signed_bytes);
    if (scheme == "rsa") {
        if (signer_key_cert.key_scheme != "rsa") {
            if (why) *why = "RSA signature but signer key is not RSA";
            return false;
        }
        bool ok = RsaVerify(signer_key_cert.rsa_modulus,
                            signer_key_cert.rsa_exponent, signature,
                            digest_alg, hash);
        if (!ok && why) *why = "RSA signature does not verify";
        return ok;
    }
    if (scheme == "ecdsa") {
        if (signer_key_cert.key_scheme != "ecdsa") {
            if (why) *why = "ECDSA signature but signer key is not EC";
            return false;
        }
        bool ok = EcdsaVerify(signer_key_cert.ec_curve,
                              signer_key_cert.ec_point, signature, hash);
        if (!ok && why) *why = "ECDSA signature does not verify";
        return ok;
    }
    if (why) *why = "unsupported signature scheme: " + scheme;
    return false;
}

} // namespace

std::string Sha1Hex(const uint8_t* data, size_t len) {
    Sha1 s;
    uint8_t out[20];
    static const uint8_t dummy = 0;
    s.Digest(data ? data : &dummy, data ? len : 0, out);
    return HexOf(out, 20);
}
std::string Base64Encode(const std::vector<uint8_t>& v) {
    static const char* k =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < v.size(); i += 3) {
        uint32_t n = (uint32_t)v[i] << 16;
        if (i + 1 < v.size()) n |= (uint32_t)v[i+1] << 8;
        if (i + 2 < v.size()) n |= v[i+2];
        o += k[(n >> 18) & 63];
        o += k[(n >> 12) & 63];
        o += i + 1 < v.size() ? k[(n >> 6) & 63] : '=';
        o += i + 2 < v.size() ? k[n & 63] : '=';
    }
    return o;
}
bool Base64Decode(const std::string& s, std::vector<uint8_t>* out) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<uint8_t> result;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : s) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        int v = val(c);
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            result.push_back((uint8_t)(acc >> bits));
        }
    }
    *out = result;
    return true;
}
X509CertInfo ParseX509(const std::vector<uint8_t>& der) {
    CertCore core;
    ParseCertCore(der, &core);
    return core.info;
}
bool CertBytesFromPemOrDer(const std::vector<uint8_t>& in,
                           std::vector<uint8_t>* der_out) {
    std::string text(in.begin(), in.end());
    size_t begin = text.find("-----BEGIN CERTIFICATE-----");
    if (begin == std::string::npos) {
        // Assume DER; validate by parsing.
        if (!ParseX509(in).parsed) return false;
        *der_out = in;
        return true;
    }
    size_t body = begin + 27;
    size_t end = text.find("-----END CERTIFICATE-----", body);
    if (end == std::string::npos) return false;
    std::vector<uint8_t> der;
    if (!Base64Decode(text.substr(body, end - body), &der)) return false;
    if (!ParseX509(der).parsed) return false;
    *der_out = der;
    return true;
}
bool VerifyCertSignature(const X509CertInfo& child,
                         const X509CertInfo& parent, std::string* why) {
    CertCore c, p;
    if (!ParseCertCore(child.der, &c) || !ParseCertCore(parent.der, &p)) {
        if (why) *why = "unparseable certificate";
        return false;
    }
    return VerifyWithKey(p, c.sig_scheme, c.sig_digest, c.tbs_raw,
                         c.signature, why);
}

std::vector<PresetAnchor> MicrosoftPresetAnchors() {
    // Published SHA-1 thumbprints of the Microsoft Secure Boot db CAs.
    // Fingerprints only — certificate bytes are not redistributed here.
    // Sources: Microsoft Tech Community "Signing with the new 2023
    // Microsoft UEFI certificates" (UEFI CA 2011/2023, Option ROM 2023)
    // and Dell/Microsoft db listings (Windows Production PCA 2011,
    // Windows UEFI CA 2023), checked Dec 20, 2026.
    return {
        {"Microsoft Corporation UEFI CA 2011",
         "46def63b5ce61cf8ba0de2e6639c1019d0ed14f3", "db"},
        {"Microsoft Windows Production PCA 2011",
         "580a6f4cc4e4b669b9ebdc1b2b3e087b80d0678d", "db"},
        {"Microsoft UEFI CA 2023",
         "b5eeb4a6706048073f0ed296e7f580a790b59eaa", "db"},
        {"Windows UEFI CA 2023",
         "45a0fa32604773c82433c3b7d59e7466b3ac0c67", "db"},
        {"Microsoft Option ROM UEFI CA 2023",
         "3fb39e2b8bd183bf9e4594e72183ca60afcd4277", "db"},
    };
}

// ------------------------------------------------------- Authenticode
namespace {
bool PeLayout(const std::vector<uint8_t>& img, size_t* opt_off,
              uint32_t* cert_addr, uint32_t* cert_size) {
    if (img.size() < 0x40 || img[0] != 'M' || img[1] != 'Z') return false;
    auto r32 = [&](size_t o) {
        return (uint32_t)img[o] | ((uint32_t)img[o+1] << 8) |
               ((uint32_t)img[o+2] << 16) | ((uint32_t)img[o+3] << 24);
    };
    uint32_t pe = r32(0x3C);
    if ((uint64_t)pe + 24 > img.size() ||
        std::memcmp(img.data() + pe, "PE\0\0", 4) != 0) return false;
    size_t opt = pe + 24;
    if (opt + 96 > img.size()) return false;
    uint16_t magic = (uint16_t)(img[opt] | (img[opt+1] << 8));
    size_t dd = opt + (magic == 0x20B ? 112 : 96);
    if (dd + 5 * 8 > img.size()) return false;
    *opt_off = opt;
    *cert_addr = r32(dd + 4 * 8);
    *cert_size = r32(dd + 4 * 8 + 4);
    return true;
}
} // namespace

std::string AuthenticodePeHashHex(const std::vector<uint8_t>& image,
                                  const std::string& alg) {
    size_t opt = 0;
    uint32_t cert_addr = 0, cert_size = 0;
    if (!PeLayout(image, &opt, &cert_addr, &cert_size)) return "";
    size_t dd_entry = opt + (image[opt] == 0x0B && image[opt+1] == 0x02
                                 ? 112 : 96) + 4 * 8;
    // Hash: [0, checksum) + [checksum+4, certDirEntry) +
    //       [certDirEntry+8, certTableStart) + any extra data after the
    //       certificate table excluding final padding (Authenticode spec;
    //       images here normally end at the cert table).
    std::vector<uint8_t> hashed;
    auto append = [&](size_t from, size_t to) {
        if (to > image.size()) to = image.size();
        if (from < to)
            hashed.insert(hashed.end(), image.begin() + from,
                          image.begin() + to);
    };
    append(0, opt + 64);
    append(opt + 68, dd_entry);
    size_t body_end = cert_addr ? cert_addr : image.size();
    append(dd_entry + 8, body_end);
    if (cert_addr && (uint64_t)cert_addr + cert_size < image.size()) {
        size_t extra = image.size() - (cert_addr + cert_size);
        // Trailing bytes beyond an 8-byte boundary are not hashed.
        append(cert_addr + cert_size,
               cert_addr + cert_size + (extra & ~size_t(7)));
    }
    return HexOf(HashBytes(alg, hashed));
}

AuthenticodeResult VerifyPeAuthenticode(
    const std::vector<uint8_t>& image,
    const std::vector<std::vector<uint8_t>>& db_certs_der,
    const std::vector<std::string>& dbx_cert_sha256,
    const std::vector<PresetAnchor>& preset_anchors,
    int64_t now_unix) {
    AuthenticodeResult r;
    if (now_unix <= 0) now_unix = (int64_t)std::time(nullptr);
    size_t opt = 0;
    uint32_t cert_addr = 0, cert_size = 0;
    if (!PeLayout(image, &opt, &cert_addr, &cert_size) ||
        cert_addr == 0 || cert_size < 8 ||
        (uint64_t)cert_addr + cert_size > image.size()) {
        r.reason = "no Authenticode certificate table (unsigned image)";
        return r;
    }
    r.present = true;
    auto r16 = [&](size_t o) {
        return (uint16_t)(image[o] | (image[o+1] << 8));
    };
    auto r32 = [&](size_t o) {
        return (uint32_t)image[o] | ((uint32_t)image[o+1] << 8) |
               ((uint32_t)image[o+2] << 16) | ((uint32_t)image[o+3] << 24);
    };
    uint32_t win_cert_len = r32(cert_addr);
    uint16_t win_cert_type = r16(cert_addr + 6);
    if (win_cert_len < 8 || win_cert_len > cert_size ||
        win_cert_type != 0x0002) { // WIN_CERT_TYPE_PKCS_SIGNED_DATA
        r.reason = "certificate table is not PKCS#7 SignedData";
        return r;
    }
    std::vector<uint8_t> p7 = Slice(image, cert_addr + 8, win_cert_len - 8);
    Node root;
    if (!ReadNode(p7, 0, p7.size(), &root) || root.tag != 0x30) {
        r.reason = "PKCS#7 blob does not parse as DER";
        return r;
    }
    auto top = Children(p7, root);
    if (top.size() != 2 || OidString(p7, top[0]) != "1.2.840.113549.1.7.2") {
        r.reason = "PKCS#7 content is not SignedData";
        return r;
    }
    auto wrapped = Children(p7, top[1]); // [0] EXPLICIT SignedData
    if (wrapped.empty() || wrapped[0].tag != 0x30) {
        r.reason = "SignedData sequence missing";
        return r;
    }
    auto sd = Children(p7, wrapped[0]);
    if (sd.size() < 4) {
        r.reason = "SignedData too short";
        return r;
    }
    // sd: version, digestAlgorithms SET, contentInfo, [0] certs?, signerInfos SET
    Node content_info = sd[2];
    std::vector<CertCore> pool;
    Node signer_infos;
    bool have_signers = false;
    for (size_t i = 3; i < sd.size(); ++i) {
        if (sd[i].cls == 2 && sd[i].tag_num == 0) {
            // Certificates: concatenated DER certs inside [0] IMPLICIT.
            size_t off = sd[i].content, end = sd[i].content + sd[i].len;
            while (off < end) {
                Node cert_node;
                if (!ReadNode(p7, off, end, &cert_node)) break;
                CertCore core;
                if (ParseCertCore(RawOf(p7, cert_node), &core)) {
                    r.certs.push_back(core.info);
                    pool.push_back(core);
                }
                off += cert_node.total;
            }
        } else if (sd[i].tag == 0x31) {
            signer_infos = sd[i];
            have_signers = true;
        }
    }
    if (!have_signers) {
        r.reason = "SignedData has no signerInfos";
        return r;
    }
    r.pkcs7_parsed = true;

    // Encapsulated content: SpcIndirectDataContent, possibly wrapped in
    // an OCTET STRING by some signers (OpenSSL CMS); accept both.
    // Per RFC 2315 §9.3 / Microsoft Authenticode, messageDigest hashes the
    // inner value octets of SpcIndirectDataContent (excluding outer tag+len).
    std::vector<uint8_t> content_bytes;
    std::vector<uint8_t> content_value_bytes;
    std::string content_type;
    {
        auto ci = Children(p7, content_info);
        if (ci.size() >= 1) content_type = OidString(p7, ci[0]);
        if (ci.size() >= 2) {
            auto inner = Children(p7, ci[1]);
            if (!inner.empty()) {
                if (inner[0].tag == 0x04) {
                    content_bytes = ContentOf(p7, inner[0]);
                    content_value_bytes = content_bytes;
                } else {
                    content_bytes = RawOf(p7, inner[0]);
                    content_value_bytes = ContentOf(p7, inner[0]);
                }
            }
        }
    }
    if (content_bytes.empty()) {
        r.reason = "SignedData carries no encapsulated content";
        return r;
    }
    // SpcIndirectDataContent ::= SEQUENCE { data, messageDigest DigestInfo }
    std::string spc_digest_alg;
    std::vector<uint8_t> spc_digest;
    {
        Node spc;
        if (ReadNode(content_bytes, 0, content_bytes.size(), &spc) &&
            spc.tag == 0x30) {
            auto parts = Children(content_bytes, spc);
            if (parts.size() == 2) {
                auto di = Children(content_bytes, parts[1]);
                if (di.size() == 2) {
                    spc_digest_alg = DigestAlgFromOid(
                        AlgOid(content_bytes, di[0]));
                    spc_digest = ContentOf(content_bytes, di[1]);
                }
            }
        }
    }
    if (spc_digest_alg.empty()) {
        r.reason = "encapsulated content is not SpcIndirectDataContent "
                   "(content type " + content_type + ")";
        return r;
    }
    r.digest_alg = spc_digest_alg;
    std::string pe_hash = AuthenticodePeHashHex(image, spc_digest_alg);
    r.content_digest_ok = pe_hash == HexOf(spc_digest);
    if (!r.content_digest_ok) {
        r.reason = "image bytes do not match the signed digest "
                   "(tampered or corrupted after signing)";
        return r;
    }

    // First signerInfo (Authenticode images have one primary signer).
    auto signers = Children(p7, signer_infos);
    if (signers.empty()) {
        r.reason = "signerInfos is empty";
        return r;
    }
    auto si = Children(p7, signers[0]);
    // si: version, issuerAndSerialNumber|subjectKeyId, digestAlg,
    //     [0] authenticatedAttributes?, digestEncryptionAlg, signature,
    //     [1] unauthenticatedAttributes? (PKCS#9 countersignature timestamp)
    if (si.size() < 5) {
        r.reason = "signerInfo too short";
        return r;
    }
    std::string signer_issuer_raw_hex, signer_serial_hex;
    {
        auto ias = Children(p7, si[1]);
        if (ias.size() == 2) {
            signer_issuer_raw_hex = HexOf(RawOf(p7, ias[0]));
            signer_serial_hex = HexOf(ContentOf(p7, ias[1]));
        }
    }
    std::string si_digest_alg = DigestAlgFromOid(AlgOid(p7, si[2]));
    size_t idx = 3;
    Node attrs_node;
    bool have_attrs = false;
    if (idx < si.size() && si[idx].cls == 2 && si[idx].tag_num == 0) {
        attrs_node = si[idx++];
        have_attrs = true;
    }
    if (idx + 1 >= si.size()) {
        r.reason = "signerInfo missing signature";
        return r;
    }
    std::string enc_oid = AlgOid(p7, si[idx]);
    std::string scheme;
    if (enc_oid == "1.2.840.113549.1.1.1") scheme = "rsa";
    else if (enc_oid == "1.2.840.10045.2.1" ||
             enc_oid == "1.2.840.10045.4.3.2" ||
             enc_oid == "1.2.840.10045.4.3.3" ||
             enc_oid == "1.2.840.10045.4.3.4") scheme = "ecdsa";
    std::vector<uint8_t> signature = ContentOf(p7, si[idx + 1]);

    // Authenticated attributes: messageDigest + signingTime.
    std::vector<uint8_t> attr_message_digest;
    int64_t signing_time = 0;
    if (have_attrs) {
        size_t off = attrs_node.content, end = attrs_node.content + attrs_node.len;
        while (off < end) {
            Node attr;
            if (!ReadNode(p7, off, end, &attr)) break;
            auto parts = Children(p7, attr);
            if (parts.size() == 2) {
                std::string oid = OidString(p7, parts[0]);
                auto values = Children(p7, parts[1]);
                if (!values.empty()) {
                    if (oid == "1.2.840.113549.1.9.4") // messageDigest
                        attr_message_digest = ContentOf(p7, values[0]);
                    else if (oid == "1.2.840.113549.1.9.5") // signingTime
                        ParseAsn1Time(p7, values[0], &signing_time);
                }
            }
            off += attr.total;
        }
    }
    // Check unauthenticatedAttributes [1] for PKCS#9 countersignature (1.2.840.113549.1.9.6)
    // or Microsoft RFC 3161 TimeStampToken (1.3.6.1.4.1.311.3.3.1) signingTime.
    if (signing_time == 0 && idx + 2 < si.size() &&
        si[idx + 2].cls == 2 && si[idx + 2].tag_num == 1) {
        size_t uoff = si[idx + 2].content;
        size_t uend = uoff + si[idx + 2].len;
        while (uoff < uend && signing_time == 0) {
            Node uattr;
            if (!ReadNode(p7, uoff, uend, &uattr)) break;
            auto parts = Children(p7, uattr);
            if (parts.size() == 2) {
                std::string uoid = OidString(p7, parts[0]);
                auto vals = Children(p7, parts[1]);
                if (uoid == "1.2.840.113549.1.9.6") {
                    for (auto& cs_node : vals) {
                        auto csi = Children(p7, cs_node);
                        for (auto& field : csi) {
                            if (field.cls == 2 && field.tag_num == 0) {
                                size_t aoff = field.content, aend = aoff + field.len;
                                while (aoff < aend && signing_time == 0) {
                                    Node ca;
                                    if (!ReadNode(p7, aoff, aend, &ca)) break;
                                    auto cparts = Children(p7, ca);
                                    if (cparts.size() == 2 &&
                                        OidString(p7, cparts[0]) == "1.2.840.113549.1.9.5") {
                                        auto cvals = Children(p7, cparts[1]);
                                        if (!cvals.empty())
                                            ParseAsn1Time(p7, cvals[0], &signing_time);
                                    }
                                    aoff += ca.total;
                                }
                            }
                        }
                    }
                } else if (uoid == "1.3.6.1.4.1.311.3.3.1" && !vals.empty()) {
                    // RFC 3161 TimeStampToken: ContentInfo -> SignedData -> encapContentInfo (id-ct-TSTInfo) -> OCTET STRING -> TSTInfo { ver, policy, imprint, serial, genTime }
                    auto ts_ci = Children(p7, vals[0]);
                    if (ts_ci.size() >= 2) {
                        auto ts_ctx = Children(p7, ts_ci[1]);
                        if (!ts_ctx.empty()) {
                            auto ts_sd = Children(p7, ts_ctx[0]);
                            if (ts_sd.size() >= 3) {
                                auto ts_eci = Children(p7, ts_sd[2]);
                                if (ts_eci.size() >= 2 && OidString(p7, ts_eci[0]) == "1.2.840.113549.1.9.16.1.4") {
                                    auto ts_inner = Children(p7, ts_eci[1]);
                                    if (!ts_inner.empty() && ts_inner[0].tag == 0x04) {
                                        auto tst_bytes = ContentOf(p7, ts_inner[0]);
                                        Node tst_seq;
                                        if (ReadNode(tst_bytes, 0, tst_bytes.size(), &tst_seq) && tst_seq.tag == 0x30) {
                                            auto tst_fields = Children(tst_bytes, tst_seq);
                                            if (tst_fields.size() >= 5) {
                                                ParseAsn1Time(tst_bytes, tst_fields[4], &signing_time);
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            uoff += uattr.total;
        }
    }
    if (si_digest_alg.empty()) {
        r.reason = "unsupported signer digest algorithm";
        return r;
    }
    std::vector<uint8_t> content_hash = HashBytes(si_digest_alg, content_value_bytes);
    std::vector<uint8_t> raw_hash = (content_bytes != content_value_bytes)
        ? HashBytes(si_digest_alg, content_bytes)
        : content_hash;
    r.message_digest_ok = have_attrs &&
        (attr_message_digest == content_hash || attr_message_digest == raw_hash);
    if (have_attrs && !r.message_digest_ok) {
        r.reason = "signed messageDigest attribute does not match content";
        return r;
    }

    // Locate signer certificate in the pool.
    const CertCore* signer = nullptr;
    for (auto& c : pool) {
        if (HexOf(c.issuer_raw) == signer_issuer_raw_hex &&
            LowerStr(c.info.serial_hex) == LowerStr(signer_serial_hex)) {
            signer = &c;
            break;
        }
    }
    if (!signer && pool.size() == 1) signer = &pool[0];
    if (!signer) {
        r.reason = "signer certificate not present in PKCS#7";
        return r;
    }
    r.signer_cn = signer->info.subject_cn;
    r.issuer_cn = signer->info.issuer_cn;

    // Signature over DER SET OF attributes (tag replaced 0xA0 -> 0x31),
    // or over the content itself when there are no attributes.
    std::vector<uint8_t> signed_bytes;
    if (have_attrs) {
        signed_bytes = RawOf(p7, attrs_node);
        signed_bytes[0] = 0x31;
    } else {
        signed_bytes = content_bytes;
    }
    std::string why;
    r.signature_ok = VerifyWithKey(*signer, scheme, si_digest_alg,
                                   signed_bytes, signature, &why);
    if (!r.signature_ok) {
        r.reason = "signerInfo signature invalid: " + why;
        return r;
    }

    // Revocation by dbx certificate fingerprint (any chain member).
    auto is_revoked = [&](const CertCore& c) {
        for (auto& fp : dbx_cert_sha256)
            if (LowerStr(fp) == c.info.sha256) return true;
        return false;
    };
    if (is_revoked(*signer)) {
        r.revoked = true;
        r.reason = "signer certificate " + r.signer_cn +
                   " is revoked in dbx (sha256 " + signer->info.sha256 + ")";
        return r;
    }

    // Validity: leaf at signingTime when present, else now.
    int64_t leaf_time = signing_time ? signing_time : now_unix;
    if (leaf_time < signer->info.not_before ||
        leaf_time > signer->info.not_after) {
        r.expired = true;
        r.reason = "signer certificate " + r.signer_cn +
                   " was expired/not yet valid at signing time";
        return r;
    }

    // Chain building to a db certificate or preset fingerprint anchor.
    std::vector<CertCore> anchors;
    for (auto& der : db_certs_der) {
        CertCore core;
        if (ParseCertCore(der, &core)) anchors.push_back(core);
    }
    const CertCore* current = signer;
    std::vector<std::string> seen;
    for (int depth = 0; depth < 8; ++depth) {
        if (is_revoked(*current)) {
            r.revoked = true;
            r.reason = "chain certificate " + current->info.subject_cn +
                       " is revoked in dbx";
            return r;
        }
        for (auto& a : anchors) {
            if (a.info.sha256 == current->info.sha256) {
                r.chain_trusted = true;
                r.anchor_name = a.info.subject_cn;
                r.reason = "Authenticode chain verified to enrolled db "
                           "certificate " + r.anchor_name +
                           " (signer " + r.signer_cn + ")";
                return r;
            }
        }
        for (auto& preset : preset_anchors) {
            if (LowerStr(preset.sha1) == current->info.sha1) {
                r.chain_trusted = true;
                r.anchor_name = preset.name;
                r.reason = "Authenticode chain verified to Microsoft "
                           "preset anchor " + preset.name +
                           " (fingerprint match; signer " + r.signer_cn + ")";
                return r;
            }
        }
        if (current->info.self_signed) {
            r.reason = "certificate chain ends at untrusted root " +
                       current->info.subject_cn +
                       " (not an enrolled db certificate or Microsoft "
                       "preset anchor)";
            return r;
        }
        if (std::find(seen.begin(), seen.end(), current->info.sha256) !=
            seen.end()) break;
        seen.push_back(current->info.sha256);
        // Find issuer among pool + anchors, verifying the signature.
        const CertCore* issuer = nullptr;
        std::string issuer_why;
        auto consider = [&](const CertCore& cand) {
            if (issuer) return;
            if (cand.subject_raw != current->issuer_raw) return;
            std::string w;
            if (VerifyWithKey(cand, current->sig_scheme, current->sig_digest,
                              current->tbs_raw, current->signature, &w)) {
                issuer = &cand;
            } else {
                issuer_why = w;
            }
        };
        for (auto& c : pool) consider(c);
        for (auto& a : anchors) consider(a);
        if (!issuer) {
            r.reason = "certificate chain does not reach an enrolled db "
                       "certificate or Microsoft preset anchor (issuer " +
                       current->info.issuer_cn + " not trusted" +
                       (issuer_why.empty() ? "" : "; " + issuer_why) + ")";
            return r;
        }
        // Intermediate validity at signing/now (anchor expiry itself is
        // not enforced, matching UEFI db behavior for enrolled CAs).
        bool issuer_is_anchor = false;
        for (auto& a : anchors)
            if (a.info.sha256 == issuer->info.sha256) issuer_is_anchor = true;
        for (auto& preset : preset_anchors)
            if (LowerStr(preset.sha1) == issuer->info.sha1)
                issuer_is_anchor = true;
        if (!issuer_is_anchor &&
            (leaf_time < issuer->info.not_before ||
             leaf_time > issuer->info.not_after)) {
            r.expired = true;
            r.reason = "intermediate certificate " +
                       issuer->info.subject_cn +
                       " was expired/not yet valid at signing time";
            return r;
        }
        current = issuer;
    }
    r.reason = "certificate chain too long or cyclic";
    return r;
}

// --------------------------------------------------------- OVMF NVRAM
namespace {
void PutU32(std::vector<uint8_t>* out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out->push_back((uint8_t)(v >> (8 * i)));
}
bool GetU32(const std::vector<uint8_t>& in, size_t* off, uint32_t* v) {
    if (*off + 4 > in.size()) return false;
    *v = (uint32_t)in[*off] | ((uint32_t)in[*off+1] << 8) |
         ((uint32_t)in[*off+2] << 16) | ((uint32_t)in[*off+3] << 24);
    *off += 4;
    return true;
}
// EFI GUID wire format: Data1/2/3 little-endian, Data4 as-is.
std::vector<uint8_t> GuidBytes(uint32_t d1, uint16_t d2, uint16_t d3,
                               const uint8_t d4[8]) {
    std::vector<uint8_t> g;
    PutU32(&g, d1);
    g.push_back((uint8_t)d2); g.push_back((uint8_t)(d2 >> 8));
    g.push_back((uint8_t)d3); g.push_back((uint8_t)(d3 >> 8));
    g.insert(g.end(), d4, d4 + 8);
    return g;
}
std::vector<uint8_t> CertX509Guid() { // EFI_CERT_X509_GUID
    static const uint8_t d4[8] = {0x87,0xb5,0xab,0x15,0x5c,0x2b,0xf0,0x72};
    return GuidBytes(0xa5c059a1, 0x94e4, 0x4aa7, d4);
}
std::vector<uint8_t> CertSha256Guid() { // EFI_CERT_SHA256_GUID
    static const uint8_t d4[8] = {0xac,0xa9,0x41,0xf9,0x36,0x93,0x43,0x28};
    return GuidBytes(0xc1c41626, 0x504c, 0x4092, d4);
}
std::vector<uint8_t> NoWareOwnerGuid() {
    static const uint8_t d4[8] = {'N','o','W','a','r','e','S','B'};
    return GuidBytes(0x4e6f5761, 0x7265, 0x2800, d4);
}
std::vector<uint8_t> HexToBytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back((uint8_t)std::stoi(hex.substr(i, 2), nullptr, 16));
    return out;
}
// One EFI_SIGNATURE_LIST with a single entry (cert sizes vary, so one
// list per certificate is the common EDK2 layout; hashes share a list).
void AppendSignatureList(std::vector<uint8_t>* out,
                         const std::vector<uint8_t>& type_guid,
                         const std::vector<std::vector<uint8_t>>& entries) {
    if (entries.empty()) return;
    size_t sig_size = 16 + entries[0].size();
    uint32_t list_size = (uint32_t)(28 + sig_size * entries.size());
    out->insert(out->end(), type_guid.begin(), type_guid.end());
    PutU32(out, list_size);
    PutU32(out, 0); // SignatureHeaderSize
    PutU32(out, (uint32_t)sig_size);
    auto owner = NoWareOwnerGuid();
    for (auto& e : entries) {
        out->insert(out->end(), owner.begin(), owner.end());
        out->insert(out->end(), e.begin(), e.end());
    }
}
void AppendVar(std::vector<uint8_t>* out, const std::string& name,
               const std::vector<uint8_t>& value) {
    PutU32(out, (uint32_t)name.size());
    out->insert(out->end(), name.begin(), name.end());
    PutU32(out, (uint32_t)value.size());
    out->insert(out->end(), value.begin(), value.end());
}
} // namespace

std::vector<uint8_t> BuildOvmfVars(const SecureBootStore& store) {
    std::vector<uint8_t> out;
    const char* magic = "NOWARE-OVMF-VARS1\n";
    out.insert(out.end(), magic, magic + std::strlen(magic));
    bool secure = store.mode == SecureBootMode::Enforce;
    AppendVar(&out, "SecureBoot", {(uint8_t)(secure ? 1 : 0)});
    AppendVar(&out, "SetupMode",
              {(uint8_t)(store.mode == SecureBootMode::SetupMode ? 1 : 0)});
    std::vector<uint8_t> db;
    for (auto& cert : store.db_certs)
        AppendSignatureList(&db, CertX509Guid(), {cert});
    std::vector<std::vector<uint8_t>> db_hashes;
    for (auto& h : store.db_hashes) db_hashes.push_back(HexToBytes(h));
    AppendSignatureList(&db, CertSha256Guid(), db_hashes);
    AppendVar(&out, "db", db);
    std::vector<uint8_t> dbx;
    std::vector<std::vector<uint8_t>> dbx_hashes;
    for (auto& h : store.dbx_hashes) dbx_hashes.push_back(HexToBytes(h));
    for (auto& h : store.dbx_cert_sha256) dbx_hashes.push_back(HexToBytes(h));
    AppendSignatureList(&dbx, CertSha256Guid(), dbx_hashes);
    AppendVar(&out, "dbx", dbx);
    // Sidecar-only records OVMF cannot represent (fingerprint anchors /
    // cert-fingerprint revocations) so the store round-trips exactly.
    std::string preset_text;
    for (auto& a : store.preset_anchors)
        preset_text += a.name + "|" + LowerStr(a.sha1) + "|" + a.role + "\n";
    AppendVar(&out, "NoWarePresetAnchors",
              std::vector<uint8_t>(preset_text.begin(), preset_text.end()));
    std::string dbxcert_text;
    for (auto& h : store.dbx_cert_sha256) dbxcert_text += h + "\n";
    AppendVar(&out, "NoWareDbxCertFingerprints",
              std::vector<uint8_t>(dbxcert_text.begin(), dbxcert_text.end()));
    return out;
}

bool ParseOvmfVars(const std::vector<uint8_t>& vars, SecureBootStore* out,
                   std::string* err) {
    const char* magic = "NOWARE-OVMF-VARS1\n";
    size_t magic_len = std::strlen(magic);
    if (vars.size() < magic_len ||
        std::memcmp(vars.data(), magic, magic_len) != 0) {
        if (err) *err = "not a NoWare OVMF vars sidecar (bad magic)";
        return false;
    }
    SecureBootStore store;
    store.mode = SecureBootMode::Off;
    size_t off = magic_len;
    auto parse_sig_lists = [&](const std::vector<uint8_t>& blob, bool revoked) {
        size_t p = 0;
        while (p + 28 <= blob.size()) {
            std::vector<uint8_t> type(blob.begin() + p, blob.begin() + p + 16);
            auto u32 = [&](size_t o) {
                return (uint32_t)blob[o] | ((uint32_t)blob[o+1] << 8) |
                       ((uint32_t)blob[o+2] << 16) | ((uint32_t)blob[o+3] << 24);
            };
            uint32_t list_size = u32(p + 16);
            uint32_t header_size = u32(p + 20);
            uint32_t sig_size = u32(p + 24);
            if (list_size < 28 || p + list_size > blob.size() ||
                sig_size < 16) return false;
            size_t entry = p + 28 + header_size;
            size_t list_end = p + list_size;
            while (entry + sig_size <= list_end) {
                std::vector<uint8_t> data(blob.begin() + entry + 16,
                                          blob.begin() + entry + sig_size);
                if (type == CertX509Guid()) {
                    if (revoked) store.RevokeCertFingerprint(Sha256Hex(data));
                    else store.EnrollCert(data);
                } else if (type == CertSha256Guid()) {
                    store.EnrollHash(HexOf(data), revoked);
                }
                entry += sig_size;
            }
            p += list_size;
        }
        return p == blob.size();
    };
    bool setup_mode = false, secure_boot = false;
    std::string preset_text, dbxcert_text;
    while (off < vars.size()) {
        uint32_t name_len = 0, value_len = 0;
        if (!GetU32(vars, &off, &name_len) || off + name_len > vars.size()) {
            if (err) *err = "truncated OVMF vars record";
            return false;
        }
        std::string name(vars.begin() + off, vars.begin() + off + name_len);
        off += name_len;
        if (!GetU32(vars, &off, &value_len) || off + value_len > vars.size()) {
            if (err) *err = "truncated OVMF vars value";
            return false;
        }
        std::vector<uint8_t> value(vars.begin() + off,
                                   vars.begin() + off + value_len);
        off += value_len;
        if (name == "SecureBoot") secure_boot = !value.empty() && value[0];
        else if (name == "SetupMode") setup_mode = !value.empty() && value[0];
        else if (name == "db") { if (!parse_sig_lists(value, false)) {
            if (err) *err = "bad db EFI_SIGNATURE_LIST"; return false; } }
        else if (name == "dbx") { if (!parse_sig_lists(value, true)) {
            if (err) *err = "bad dbx EFI_SIGNATURE_LIST"; return false; } }
        else if (name == "NoWarePresetAnchors")
            preset_text.assign(value.begin(), value.end());
        else if (name == "NoWareDbxCertFingerprints")
            dbxcert_text.assign(value.begin(), value.end());
    }
    store.mode = setup_mode ? SecureBootMode::SetupMode
                 : secure_boot ? SecureBootMode::Enforce
                               : SecureBootMode::Off;
    // Restore exact cert-fingerprint revocations (they also appear as
    // dbx hash entries above; move them out of dbx_hashes).
    size_t pos = 0;
    while (pos < dbxcert_text.size()) {
        size_t nl = dbxcert_text.find('\n', pos);
        std::string line = dbxcert_text.substr(
            pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? dbxcert_text.size() : nl + 1;
        if (line.empty()) continue;
        store.RevokeCertFingerprint(line);
        auto& v = store.dbx_hashes;
        v.erase(std::remove(v.begin(), v.end(), LowerStr(line)), v.end());
    }
    pos = 0;
    while (pos < preset_text.size()) {
        size_t nl = preset_text.find('\n', pos);
        std::string line = preset_text.substr(
            pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? preset_text.size() : nl + 1;
        if (line.empty()) continue;
        size_t p1 = line.find('|');
        size_t p2 = p1 == std::string::npos ? p1 : line.find('|', p1 + 1);
        if (p1 == std::string::npos || p2 == std::string::npos) continue;
        store.preset_anchors.push_back(
            {line.substr(0, p1), line.substr(p1 + 1, p2 - p1 - 1),
             line.substr(p2 + 1)});
    }
    *out = store;
    return true;
}

std::string OvmfLaunchArgs(const std::string& ovmf_code_path,
                           const std::string& vars_path, bool secure) {
    std::string args =
        "-drive if=pflash,format=raw,unit=0,readonly=on,file=" +
        ovmf_code_path +
        " -drive if=pflash,format=raw,unit=1,file=" + vars_path;
    if (secure)
        args += " -global driver=cfi.pflash01,property=secure,value=on"
                " -machine q35,smm=on";
    return args;
}

} // namespace noware::fwboot
