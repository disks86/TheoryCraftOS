/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "Crypto/Ecc.hpp"
#include "Crypto/BigInt.hpp"

namespace crypto {

namespace {

using Num = MontEc::Num;
constexpr uint32_t kLimbs = sizeof(Num::w) / sizeof(Num::w[0]);

struct CurveParams {
  const char* p;
  const char* a;      // nullptr: a = -3 (the NIST curves), for which doubling takes a shortcut
  const char* b;
  const char* gx;
  const char* gy;
  const char* n;
};
const CurveParams kP256 = {
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
    nullptr,
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5",
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551"};
const CurveParams kP384 = {
    "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
    nullptr,
    "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
    "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
    "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f",
    "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973"};
const CurveParams kP521 = {
    "01ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
    nullptr,
    "0051953eb9618e1c9a1f929a21a0b68540eea2da725b99b315f3b8b489918ef109e156193951ec7e937b1652c0bd3bb1bf073573df883d2c34f1ef451fd46b503f00",
    "00c6858e06b70404e9cd9e3ecb662395b4429c648139053fb521f828af606b4d3dbaa14b5e77efe75928fe1dc127a2ffa8de3348b3c1856a429bf97e7e31c2e5bd66",
    "011839296a789a3bc0045c8a5fb42c7d1bd998f54449579b446817afbd17273e662c97ee72995ef42640c550b9013fad0761353c7086a272c24088be94769fd16650",
    "01fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffa51868783bf2f966b7fcc0148f709a5d03bb5c9b8899c47aebb6fb71e91386409"};

// The other curves, in EcCurve's order after P-521 (from their standards; RFC 5639, SEC 2, X9.62)
const CurveParams kOtherCurves[] = {
    // brainpoolP160r1
    {"e95e4a5f737059dc60dfc7ad95b3d8139515620f",
     "340e7be2a280eb74e2be61bada745d97e8f7c300",
     "1e589a8595423412134faa2dbdec95c8d8675e58",
     "bed5af16ea3f6a4f62938c4631eb5af7bdbcdbc3",
     "1667cb477a1a8ec338f94741669c976316da6321",
     "e95e4a5f737059dc60df5991d45029409e60fc09"},
    // brainpoolP160t1
    {"e95e4a5f737059dc60dfc7ad95b3d8139515620f",
     "e95e4a5f737059dc60dfc7ad95b3d8139515620c",
     "7a556b6dae535b7b51ed2c4d7daa7a0b5c55f380",
     "b199b13b9b34efc1397e64baeb05acc265ff2378",
     "add6718b7c7c1961f0991b842443772152c9e0ad",
     "e95e4a5f737059dc60df5991d45029409e60fc09"},
    // brainpoolP192r1
    {"c302f41d932a36cda7a3463093d18db78fce476de1a86297",
     "6a91174076b1e0e19c39c031fe8685c1cae040e5c69a28ef",
     "469a28ef7c28cca3dc721d044f4496bcca7ef4146fbf25c9",
     "c0a0647eaab6a48753b033c56cb0f0900a2f5c4853375fd6",
     "14b690866abd5bb88b5f4828c1490002e6773fa2fa299b8f",
     "c302f41d932a36cda7a3462f9e9e916b5be8f1029ac4acc1"},
    // brainpoolP192t1
    {"c302f41d932a36cda7a3463093d18db78fce476de1a86297",
     "c302f41d932a36cda7a3463093d18db78fce476de1a86294",
     "13d56ffaec78681e68f9deb43b35bec2fb68542e27897b79",
     "3ae9e58c82f63c30282e1fe7bbf43fa72c446af6f4618129",
     "097e2c5667c2223a902ab5ca449d0084b7e5b3de7ccc01c9",
     "c302f41d932a36cda7a3462f9e9e916b5be8f1029ac4acc1"},
    // brainpoolP224r1
    {"d7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0ff",
     "68a5e62ca9ce6c1c299803a6c1530b514e182ad8b0042a59cad29f43",
     "2580f63ccfe44138870713b1a92369e33e2135d266dbb372386c400b",
     "0d9029ad2c7e5cf4340823b2a87dc68c9e4ce3174c1e6efdee12c07d",
     "58aa56f772c0726f24c6b89e4ecdac24354b9e99caa3f6d3761402cd",
     "d7c134aa264366862a18302575d0fb98d116bc4b6ddebca3a5a7939f"},
    // brainpoolP224t1
    {"d7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0ff",
     "d7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0fc",
     "4b337d934104cd7bef271bf60ced1ed20da14c08b3bb64f18a60888d",
     "6ab1e344ce25ff3896424e7ffe14762ecb49f8928ac0c76029b4d580",
     "0374e9f5143e568cd23f3f4d7c0d4b1e41c8cc0d1c6abd5f1a46db4c",
     "d7c134aa264366862a18302575d0fb98d116bc4b6ddebca3a5a7939f"},
    // brainpoolP256r1
    {"a9fb57dba1eea9bc3e660a909d838d726e3bf623d52620282013481d1f6e5377",
     "7d5a0975fc2c3057eef67530417affe7fb8055c126dc5c6ce94a4b44f330b5d9",
     "26dc5c6ce94a4b44f330b5d9bbd77cbf958416295cf7e1ce6bccdc18ff8c07b6",
     "8bd2aeb9cb7e57cb2c4b482ffc81b7afb9de27e1e3bd23c23a4453bd9ace3262",
     "547ef835c3dac4fd97f8461a14611dc9c27745132ded8e545c1d54c72f046997",
     "a9fb57dba1eea9bc3e660a909d838d718c397aa3b561a6f7901e0e82974856a7"},
    // brainpoolP256t1
    {"a9fb57dba1eea9bc3e660a909d838d726e3bf623d52620282013481d1f6e5377",
     "a9fb57dba1eea9bc3e660a909d838d726e3bf623d52620282013481d1f6e5374",
     "662c61c430d84ea4fe66a7733d0b76b7bf93ebc4af2f49256ae58101fee92b04",
     "a3e8eb3cc1cfe7b7732213b23a656149afa142c47aafbc2b79a191562e1305f4",
     "2d996c823439c56d7f7b22e14644417e69bcb6de39d027001dabe8f35b25c9be",
     "a9fb57dba1eea9bc3e660a909d838d718c397aa3b561a6f7901e0e82974856a7"},
    // brainpoolP320r1
    {"d35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e27",
     "3ee30b568fbab0f883ccebd46d3f3bb8a2a73513f5eb79da66190eb085ffa9f492f375a97d860eb4",
     "520883949dfdbc42d3ad198640688a6fe13f41349554b49acc31dccd884539816f5eb4ac8fb1f1a6",
     "43bd7e9afb53d8b85289bcc48ee5bfe6f20137d10a087eb6e7871e2a10a599c710af8d0d39e20611",
     "14fdd05545ec1cc8ab4093247f77275e0743ffed117182eaa9c77877aaac6ac7d35245d1692e8ee1",
     "d35e472036bc4fb7e13c785ed201e065f98fcfa5b68f12a32d482ec7ee8658e98691555b44c59311"},
    // brainpoolP320t1
    {"d35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e27",
     "d35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e24",
     "a7f561e038eb1ed560b3d147db782013064c19f27ed27c6780aaf77fb8a547ceb5b4fef422340353",
     "925be9fb01afc6fb4d3e7d4990010f813408ab106c4f09cb7ee07868cc136fff3357f624a21bed52",
     "63ba3a7a27483ebf6671dbef7abb30ebee084e58a0b077ad42a5a0989d1ee71b1b9bc0455fb0d2c3",
     "d35e472036bc4fb7e13c785ed201e065f98fcfa5b68f12a32d482ec7ee8658e98691555b44c59311"},
    // brainpoolP384r1
    {"8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b412b1da197fb71123acd3a729901d1a71874700133107ec53",
     "7bc382c63d8c150c3c72080ace05afa0c2bea28e4fb22787139165efba91f90f8aa5814a503ad4eb04a8c7dd22ce2826",
     "04a8c7dd22ce28268b39b55416f0447c2fb77de107dcd2a62e880ea53eeb62d57cb4390295dbc9943ab78696fa504c11",
     "1d1c64f068cf45ffa2a63a81b7c13f6b8847a3e77ef14fe3db7fcafe0cbd10e8e826e03436d646aaef87b2e247d4af1e",
     "8abe1d7520f9c2a45cb1eb8e95cfd55262b70b29feec5864e19c054ff99129280e4646217791811142820341263c5315",
     "8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b31f166e6cac0425a7cf3ab6af6b7fc3103b883202e9046565"},
    // brainpoolP384t1
    {"8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b412b1da197fb71123acd3a729901d1a71874700133107ec53",
     "8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b412b1da197fb71123acd3a729901d1a71874700133107ec50",
     "7f519eada7bda81bd826dba647910f8c4b9346ed8ccdc64e4b1abd11756dce1d2074aa263b88805ced70355a33b471ee",
     "18de98b02db9a306f2afcd7235f72a819b80ab12ebd653172476fecd462aabffc4ff191b946a5f54d8d0aa2f418808cc",
     "25ab056962d30651a114afd2755ad336747f93475b7a1fca3b88f2b6a208ccfe469408584dc2b2912675bf5b9e582928",
     "8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b31f166e6cac0425a7cf3ab6af6b7fc3103b883202e9046565"},
    // brainpoolP512r1
    {"aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca703308717d4d9b009bc66842aecda12ae6a380e62881ff2f2d82c68528aa6056583a48f3",
     "7830a3318b603b89e2327145ac234cc594cbdd8d3df91610a83441caea9863bc2ded5d5aa8253aa10a2ef1c98b9ac8b57f1117a72bf2c7b9e7c1ac4d77fc94ca",
     "3df91610a83441caea9863bc2ded5d5aa8253aa10a2ef1c98b9ac8b57f1117a72bf2c7b9e7c1ac4d77fc94cadc083e67984050b75ebae5dd2809bd638016f723",
     "81aee4bdd82ed9645a21322e9c4c6a9385ed9f70b5d916c1b43b62eef4d0098eff3b1f78e2d0d48d50d1687b93b97d5f7c6d5047406a5e688b352209bcb9f822",
     "7dde385d566332ecc0eabfa9cf7822fdf209f70024a57b1aa000c55b881f8111b2dcde494a5f485e5bca4bd88a2763aed1ca2b2fa8f0540678cd1e0f3ad80892",
     "aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca70330870553e5c414ca92619418661197fac10471db1d381085ddaddb58796829ca90069"},
    // brainpoolP512t1
    {"aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca703308717d4d9b009bc66842aecda12ae6a380e62881ff2f2d82c68528aa6056583a48f3",
     "aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca703308717d4d9b009bc66842aecda12ae6a380e62881ff2f2d82c68528aa6056583a48f0",
     "7cbbbcf9441cfab76e1890e46884eae321f70c0bcb4981527897504bec3e36a62bcdfa2304976540f6450085f2dae145c22553b465763689180ea2571867423e",
     "640ece5c12788717b9c1ba06cbc2a6feba85842458c56dde9db1758d39c0313d82ba51735cdb3ea499aa77a7d6943a64f7a3f25fe26f06b51baa2696fa9035da",
     "5b534bd595f5af0fa2c892376c84ace1bb4e3019b71634c01131159cae03cee9d9932184beef216bd71df2dadf86a627306ecff96dbb8bace198b61e00f8b332",
     "aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca70330870553e5c414ca92619418661197fac10471db1d381085ddaddb58796829ca90069"},
    // prime192v1
    {"fffffffffffffffffffffffffffffffeffffffffffffffff",
     "fffffffffffffffffffffffffffffffefffffffffffffffc",
     "64210519e59c80e70fa7e9ab72243049feb8deecc146b9b1",
     "188da80eb03090f67cbf20eb43a18800f4ff0afd82ff1012",
     "07192b95ffc8da78631011ed6b24cdd573f977a11e794811",
     "ffffffffffffffffffffffff99def836146bc9b1b4d22831"},
    // secp224r1
    {"ffffffffffffffffffffffffffffffff000000000000000000000001",
     "fffffffffffffffffffffffffffffffefffffffffffffffffffffffe",
     "b4050a850c04b3abf54132565044b0b7d7bfd8ba270b39432355ffb4",
     "b70e0cbd6bb4bf7f321390b94a03c1d356c21122343280d6115c1d21",
     "bd376388b5f723fb4c22dfe6cd4375a05a07476444d5819985007e34",
     "ffffffffffffffffffffffffffff16a2e0b8f03e13dd29455c5c2a3d"},
    // secp192k1
    {"fffffffffffffffffffffffffffffffffffffffeffffee37",
     "000000000000000000000000000000000000000000000000",
     "000000000000000000000000000000000000000000000003",
     "db4ff10ec057e9ae26b07d0280b7f4341da5d1b1eae06c7d",
     "9b2f2f6d9c5628a7844163d015be86344082aa88d95e2f9d",
     "fffffffffffffffffffffffe26f2fc170f69466a74defd8d"},
    // secp256k1
    {"fffffffffffffffffffffffffffffffffffffffffffffffffffffffefffffc2f",
     "0000000000000000000000000000000000000000000000000000000000000000",
     "0000000000000000000000000000000000000000000000000000000000000007",
     "79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798",
     "483ada7726a3c4655da4fbfc0e1108a8fd17b448a68554199c47d08ffb10d4b8",
     "fffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364141"},
    // prime192v2
    {"fffffffffffffffffffffffffffffffeffffffffffffffff",
     "fffffffffffffffffffffffffffffffefffffffffffffffc",
     "cc22d6dfb95c6b25e49c0d6364a4e5980c393aa21668d953",
     "eea2bae7e1497842f2de7769cfe9c989c072ad696f48034a",
     "6574d11d69b6ec7a672bb82a083df2f2b0847de970b2de15",
     "fffffffffffffffffffffffe5fb1a724dc80418648d8dd31"},
    // prime192v3
    {"fffffffffffffffffffffffffffffffeffffffffffffffff",
     "fffffffffffffffffffffffffffffffefffffffffffffffc",
     "22123dc2395a05caa7423daeccc94760a7d462256bd56916",
     "7d29778100c65a1da1783716588dce2b8b4aee8e228f1896",
     "38a90f22637337334b49dcb66a6dc8f9978aca7648a943b0",
     "ffffffffffffffffffffffff7a62d031c83f4294f640ec13"},
    // prime239v1
    {"7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff",
     "7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc",
     "6b016c3bdcf18941d0d654921475ca71a9db2fb27d1d37796185c2942c0a",
     "0ffa963cdca8816ccc33b8642bedf905c3d358573d3f27fbbd3b3cb9aaaf",
     "7debe8e4e90a5dae6e4054ca530ba04654b36818ce226b39fccb7b02f1ae",
     "7fffffffffffffffffffffff7fffff9e5e9a9f5d9071fbd1522688909d0b"},
    // prime239v2
    {"7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff",
     "7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc",
     "617fab6832576cbbfed50d99f0249c3fee58b94ba0038c7ae84c8c832f2c",
     "38af09d98727705120c921bb5e9e26296a3cdcf2f35757a0eafd87b830e7",
     "5b0125e4dbea0ec7206da0fc01d9b081329fb555de6ef460237dff8be4ba",
     "7fffffffffffffffffffffff800000cfa7e8594377d414c03821bc582063"},
    // prime239v3
    {"7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff",
     "7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc",
     "255705fa2a306654b1f4cb03d6a750a30c250102d4988717d9ba15ab6d3e",
     "6768ae8e18bb92cfcf005c949aa2c6d94853d0e660bbf854b1c9505fe95a",
     "1607e6898f390c06bc1d552bad226f3b6fcfe48b6e818499af18e3ed6cf3",
     "7fffffffffffffffffffffff7fffff975deb41b3a6057c3c432146526551"},
};
static_assert(3 + sizeof(kOtherCurves) / sizeof(kOtherCurves[0]) == kEcCurveCount);

uint32_t hex_bytes(const char* hex, uint8_t* out) {
  uint32_t n = 0;
  auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (uint32_t i = 0; hex[i] && hex[i + 1]; i += 2) out[n++] = static_cast<uint8_t>(nib(hex[i]) * 16 + nib(hex[i + 1]));
  return n;
}

struct Point {   // Jacobian, Montgomery domain; z = 0 is the point at infinity
  Num x, y, z;
};

struct Curve {
  MontEc f;       // the field
  MontEc order;   // the group order
  Num a;          // curve constant a, Montgomery (unused when a_minus3)
  Num b;          // curve constant, Montgomery
  bool a_minus3 = true;
  Point g;
  uint32_t size = 0;   // bytes per coordinate
  bool ready = false;

  bool init(const CurveParams& params) {
    uint8_t buf[kMaxEcField];
    uint32_t n = hex_bytes(params.p, buf);
    if (!f.init(ConstByteView(buf, n))) [[unlikely]] return false;
    size = n;
    n = hex_bytes(params.n, buf);
    if (!order.init(ConstByteView(buf, n))) [[unlikely]] return false;
    Num t;
    a_minus3 = params.a == nullptr;
    if (!a_minus3) {
      n = hex_bytes(params.a, buf);
      f.load(ConstByteView(buf, n), &t);
      f.to_mont(t, &a);
    }
    n = hex_bytes(params.b, buf);
    f.load(ConstByteView(buf, n), &t);
    f.to_mont(t, &b);
    n = hex_bytes(params.gx, buf);
    f.load(ConstByteView(buf, n), &t);
    f.to_mont(t, &g.x);
    n = hex_bytes(params.gy, buf);
    f.load(ConstByteView(buf, n), &t);
    f.to_mont(t, &g.y);
    g.z = f.one();
    ready = true;
    return true;
  }

  bool is_infinity(const Point& p) const { return p.z.is_zero(); }
  Point infinity() const {
    Point p;
    p.x = f.one();
    p.y = f.one();
    return p;
  }

  void dbl(const Point& p, Point* out) const {
    if (is_infinity(p) || p.y.is_zero()) {
      *out = infinity();
      return;
    }
    Num delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
    f.sqr(p.z, &delta);
    f.sqr(p.y, &gamma);
    f.mul(p.x, gamma, &beta);
    if (a_minus3) {
      f.sub(p.x, delta, &t1);
      f.add(p.x, delta, &t2);
      f.mul(t1, t2, &alpha);
      f.add(alpha, alpha, &t1);
      f.add(t1, alpha, &alpha);   // 3 (x - delta)(x + delta) = 3 x^2 - 3 z^4
    } else {
      f.sqr(p.x, &t1);
      f.add(t1, t1, &alpha);
      f.add(alpha, t1, &alpha);   // 3 x^2
      f.sqr(delta, &t2);
      f.mul(a, t2, &t2);
      f.add(alpha, t2, &alpha);   // + a z^4
    }
    f.sqr(alpha, &x3);
    f.add(beta, beta, &t1);
    f.add(t1, t1, &t1);         // 4 beta
    f.add(t1, t1, &t2);         // 8 beta
    f.sub(x3, t2, &x3);
    f.add(p.y, p.z, &t2);
    f.sqr(t2, &z3);
    f.sub(z3, gamma, &z3);
    f.sub(z3, delta, &z3);
    f.sub(t1, x3, &t1);
    f.mul(alpha, t1, &y3);
    f.sqr(gamma, &t2);
    f.add(t2, t2, &t2);
    f.add(t2, t2, &t2);
    f.add(t2, t2, &t2);         // 8 gamma^2
    f.sub(y3, t2, &y3);
    out->x = x3;
    out->y = y3;
    out->z = z3;
  }

  void add(const Point& p, const Point& q, Point* out) const {
    if (is_infinity(p)) { *out = q; return; }
    if (is_infinity(q)) { *out = p; return; }
    Num z1z1, z2z2, u1, u2, s1, s2, h, r, t;
    f.sqr(p.z, &z1z1);
    f.sqr(q.z, &z2z2);
    f.mul(p.x, z2z2, &u1);
    f.mul(q.x, z1z1, &u2);
    f.mul(q.z, z2z2, &t);
    f.mul(p.y, t, &s1);
    f.mul(p.z, z1z1, &t);
    f.mul(q.y, t, &s2);
    f.sub(u2, u1, &h);
    f.sub(s2, s1, &r);
    if (h.is_zero()) {
      if (r.is_zero()) dbl(p, out);
      else *out = infinity();
      return;
    }
    Num h2, h3, v, x3, y3, z3;
    f.sqr(h, &h2);
    f.mul(h, h2, &h3);
    f.mul(u1, h2, &v);
    f.sqr(r, &x3);
    f.sub(x3, h3, &x3);
    f.sub(x3, v, &x3);
    f.sub(x3, v, &x3);
    f.sub(v, x3, &t);
    f.mul(r, t, &y3);
    f.mul(s1, h3, &t);
    f.sub(y3, t, &y3);
    f.mul(p.z, q.z, &t);
    f.mul(h, t, &z3);
    out->x = x3;
    out->y = y3;
    out->z = z3;
  }

  // Affine coordinates in the plain domain; false for infinity.
  bool to_affine(const Point& p, Num* x, Num* y) const {
    if (is_infinity(p)) return false;
    Num zi, zi2, zi3, ax, ay;
    f.invert_prime(p.z, &zi);
    f.sqr(zi, &zi2);
    f.mul(zi2, zi, &zi3);
    f.mul(p.x, zi2, &ax);
    f.mul(p.y, zi3, &ay);
    f.from_mont(ax, x);
    f.from_mont(ay, y);
    return true;
  }

  bool on_curve(const Num& x, const Num& y) const {   // Montgomery domain, affine
    Num lhs, rhs, t;
    f.sqr(y, &lhs);
    f.sqr(x, &t);
    f.mul(t, x, &rhs);
    if (a_minus3) {
      f.sub(rhs, x, &rhs);
      f.sub(rhs, x, &rhs);
      f.sub(rhs, x, &rhs);   // x^3 - 3x
    } else {
      f.mul(a, x, &t);
      f.add(rhs, t, &rhs);   // x^3 + ax
    }
    f.add(rhs, b, &rhs);
    return lhs == rhs;
  }

  bool parse_point(ConstByteView bytes, Point* out) const {
    if (bytes.size() != 1 + 2 * size || bytes[0] != 4) return false;
    Num x, y;
    if (!f.load(bytes.subview(1, size), &x) || !f.load(bytes.subview(1 + size, size), &y)) return false;
    if (!f.below_modulus(x) || !f.below_modulus(y)) return false;
    f.to_mont(x, &out->x);
    f.to_mont(y, &out->y);
    out->z = f.one();
    return on_curve(out->x, out->y);
  }

  bool write_point(const Point& p, uint8_t* out) const {
    Num x, y;
    if (!to_affine(p, &x, &y)) return false;
    out[0] = 4;
    return f.store(x, ByteView(out + 1, size)) && f.store(y, ByteView(out + 1 + size, size));
  }

  // k * p for a public scalar (big-endian bytes): plain double and add.
  void mul_public(const Point& p, ConstByteView k, Point* out) const {
    Point acc = infinity();
    for (uint64_t i = 0; i < k.size(); ++i)
      for (int bit = 7; bit >= 0; --bit) {
        dbl(acc, &acc);
        if ((k[i] >> bit) & 1) add(acc, p, &acc);
      }
    *out = acc;
  }

  static void cswap(Point* a, Point* b, uint32_t swap) {
    const uint32_t mask = 0 - swap;
    for (uint32_t i = 0; i < kLimbs; ++i) {
      uint32_t t = mask & (a->x.w[i] ^ b->x.w[i]);
      a->x.w[i] ^= t; b->x.w[i] ^= t;
      t = mask & (a->y.w[i] ^ b->y.w[i]);
      a->y.w[i] ^= t; b->y.w[i] ^= t;
      t = mask & (a->z.w[i] ^ b->z.w[i]);
      a->z.w[i] ^= t; b->z.w[i] ^= t;
    }
  }

  // k * p for a secret scalar in [1, n-1]: the scalar is blinded to d + n or d + 2n (always bit_length(n) + 1 bits) and run through a ladder.
  void mul_secret(const Point& p, const Num& d, Point* out) const {
    const uint32_t len = order.limbs(), nbits = order.bits();
    uint32_t t1[kLimbs + 1] = {}, t2[kLimbs + 1] = {};
    uint64_t carry = 0;
    for (uint32_t i = 0; i < kLimbs + 1; ++i) {
      const uint64_t s = static_cast<uint64_t>(i < len ? d.w[i] : 0) + (i < len ? order.modulus().w[i] : 0) + carry;
      t1[i] = static_cast<uint32_t>(s);
      carry = s >> 32;
    }
    carry = 0;
    for (uint32_t i = 0; i < kLimbs + 1; ++i) {
      const uint64_t s = static_cast<uint64_t>(t1[i]) + (i < len ? order.modulus().w[i] : 0) + carry;
      t2[i] = static_cast<uint32_t>(s);
      carry = s >> 32;
    }
    const uint32_t top = (t1[nbits >> 5] >> (nbits & 31)) & 1;   // does d + n reach bit nbits?
    const uint32_t mask = 0 - top;
    uint32_t k[kLimbs + 1];
    for (uint32_t i = 0; i < kLimbs + 1; ++i) k[i] = (t1[i] & mask) | (t2[i] & ~mask);
    Point r0 = infinity(), r1 = p;
    uint32_t previous = 0;
    for (int32_t i = static_cast<int32_t>(nbits); i >= 0; --i) {
      const uint32_t bit = (k[i >> 5] >> (i & 31)) & 1;
      cswap(&r0, &r1, bit ^ previous);
      previous = bit;
      Point sum, twice;
      add(r0, r1, &sum);
      dbl(r0, &twice);
      r1 = sum;
      r0 = twice;
    }
    cswap(&r0, &r1, previous);
    *out = r0;
  }
};

Curve g_curves[kEcCurveCount];

const Curve* curve_for(EcCurve c) {
  const uint32_t i = static_cast<uint32_t>(c);
  if (i >= kEcCurveCount) [[unlikely]] return nullptr;
  Curve& cv = g_curves[i];
  const CurveParams& params = i == 0 ? kP256 : i == 1 ? kP384 : i == 2 ? kP521 : kOtherCurves[i - 3];
  if (!cv.ready && !cv.init(params)) [[unlikely]] return nullptr;
  return &cv;
}

// A random scalar candidate: `size` random bytes with the bits above the order's length cleared (P-521's order is 521 bits in 66 bytes, so
// without the mask almost every candidate would be too large).
bool random_scalar_bytes(const Curve& c, IRandom& random, uint8_t* out) {
  if (!random.fill(ByteView(out, c.size))) [[unlikely]] return false;
  const uint32_t top_bits = c.order.bits() - 8 * (c.size - 1);      // 1 to 8
  out[0] = static_cast<uint8_t>(out[0] & (0xFFu >> (8 - top_bits)));
  return true;
}

}  // namespace

bool ec_generate_private(EcCurve curve, IRandom& random, uint8_t* private_key) {
  const Curve* c = curve_for(curve);
  if (!c) return false;
  const uint32_t size = c->size;
  for (int attempt = 0; attempt < 64; ++attempt) {
    if (!random_scalar_bytes(*c, random, private_key)) return false;
    Num d;
    if (!c->order.load(ConstByteView(private_key, size), &d)) return false;
    if (!d.is_zero() && c->order.below_modulus(d)) return true;
  }
  return false;
}

static bool scalar_from_bytes(const Curve& c, const uint8_t* bytes, Num* d) {
  if (!c.order.load(ConstByteView(bytes, c.size), d)) return false;
  return !d->is_zero() && c.order.below_modulus(*d);
}

bool ec_public_key(EcCurve curve, const uint8_t* private_key, uint8_t* point) {
  const Curve* c = curve_for(curve);
  Num d;
  if (!c || !scalar_from_bytes(*c, private_key, &d)) return false;
  Point r;
  c->mul_secret(c->g, d, &r);
  return c->write_point(r, point);
}

bool ec_point_valid(EcCurve curve, ConstByteView point) {
  const Curve* c = curve_for(curve);
  Point p;
  return c && c->parse_point(point, &p);
}

bool ec_ecdh(EcCurve curve, const uint8_t* private_key, ConstByteView peer_point, uint8_t* shared_x) {
  const Curve* c = curve_for(curve);
  Num d;
  Point peer, r;
  if (!c || !scalar_from_bytes(*c, private_key, &d) || !c->parse_point(peer_point, &peer)) return false;
  c->mul_secret(peer, d, &r);
  Num x, y;
  if (!c->to_affine(r, &x, &y)) return false;
  return c->f.store(x, ByteView(shared_x, c->size));
}

// The integer e of FIPS 186-4: the leftmost bits of the digest, as many as the order has, reduced once.
static bool digest_scalar(const Curve& c, const uint8_t* digest, uint32_t digest_length, Num* e) {
  const uint32_t nbits = c.order.bits();
  uint32_t use = digest_length;
  if (use * 8 > nbits) use = (nbits + 7) / 8;
  uint8_t e_bytes[64];
  for (uint32_t i = 0; i < use; ++i) e_bytes[i] = digest[i];
  if (digest_length * 8 > nbits) {
    const uint32_t shift = use * 8 - nbits;
    if (shift) {
      for (uint32_t i = use; i-- > 0;) e_bytes[i] = static_cast<uint8_t>((e_bytes[i] >> shift) | (i ? e_bytes[i - 1] << (8 - shift) : 0));
    }
  }
  if (!c.order.load(ConstByteView(e_bytes, use), e)) return false;
  c.order.reduce_once(e);
  return true;
}

bool ecdsa_verify(EcCurve curve, ConstByteView public_point, const uint8_t* digest, uint32_t digest_length, ConstByteView r_bytes, ConstByteView s_bytes) {
  const Curve* c = curve_for(curve);
  Point q;
  if (!c || !c->parse_point(public_point, &q)) return false;
  Num r, s;
  if (!c->order.load(r_bytes, &r) || !c->order.load(s_bytes, &s)) return false;
  if (r.is_zero() || s.is_zero() || !c->order.below_modulus(r) || !c->order.below_modulus(s)) return false;
  Num e;
  if (!digest_scalar(*c, digest, digest_length, &e)) return false;
  Num em, sm, rm, w, u1, u2;
  c->order.to_mont(e, &em);
  c->order.to_mont(s, &sm);
  c->order.to_mont(r, &rm);
  c->order.invert_prime(sm, &w);
  c->order.mul(em, w, &u1);
  c->order.mul(rm, w, &u2);
  c->order.from_mont(u1, &u1);
  c->order.from_mont(u2, &u2);
  uint8_t k1[kMaxEcField], k2[kMaxEcField];
  if (!c->order.store(u1, ByteView(k1, c->size)) || !c->order.store(u2, ByteView(k2, c->size))) [[unlikely]] return false;
  Point a, b, sum;
  c->mul_public(c->g, ConstByteView(k1, c->size), &a);
  c->mul_public(q, ConstByteView(k2, c->size), &b);
  c->add(a, b, &sum);
  Num x, y;
  if (!c->to_affine(sum, &x, &y)) return false;
  // x mod n == r (p > n, so x may exceed n once)
  c->order.reduce_once(&x);
  return x == r;
}

bool ecdsa_sign(EcCurve curve, const uint8_t* private_key, const uint8_t* digest, uint32_t digest_length, IRandom& random, uint8_t* signature) {
  const Curve* c = curve_for(curve);
  Num d, e;
  if (!c || !scalar_from_bytes(*c, private_key, &d) || !digest_scalar(*c, digest, digest_length, &e)) return false;
  const uint32_t size = c->size;
  for (int attempt = 0; attempt < 64; ++attempt) {
    uint8_t kb[kMaxEcField];
    if (!random_scalar_bytes(*c, random, kb)) return false;
    Num k;
    if (!scalar_from_bytes(*c, kb, &k)) continue;
    Point rp;
    c->mul_secret(c->g, k, &rp);
    Num x, y, r;
    if (!c->to_affine(rp, &x, &y)) continue;
    uint8_t xb[kMaxEcField];
    if (!c->f.store(x, ByteView(xb, size)) || !c->order.load(ConstByteView(xb, size), &r)) continue;
    c->order.reduce_once(&r);
    if (r.is_zero()) continue;
    Num km, rm, dm, em, t, sum, kinv, sm, s;
    c->order.to_mont(k, &km);
    c->order.to_mont(r, &rm);
    c->order.to_mont(d, &dm);
    c->order.to_mont(e, &em);
    c->order.mul(rm, dm, &t);
    c->order.add(em, t, &sum);
    c->order.invert_prime(km, &kinv);
    c->order.mul(kinv, sum, &sm);
    c->order.from_mont(sm, &s);
    if (s.is_zero()) continue;
    return c->order.store(r, ByteView(signature, size)) && c->order.store(s, ByteView(signature + size, size));
  }
  return false;
}

}  // namespace crypto
