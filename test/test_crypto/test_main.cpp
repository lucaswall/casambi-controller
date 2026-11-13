// The primitives against their standards' own vectors, then the Casambi transport against
// vectors produced by casambi-bt 0.4.0b5's Encryptor and handshake code with synthetic keys:
// network key 30..3f, device nonce a0..af, and P-256 private keys 0x11..11 (device) and
// 0x22..22 (controller).

#include <unity.h>

#include <cstdio>
#include <cstring>

#include "casambi_crypto.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static size_t unhex(const char *hex, uint8_t *out) {
  size_t n = 0;
  for (; hex[2 * n] && hex[2 * n + 1]; n++) {
    unsigned v = 0;
    sscanf(hex + 2 * n, "%2x", &v);
    out[n] = static_cast<uint8_t>(v);
  }
  return n;
}

static void assert_hex(const char *expected, const uint8_t *got, size_t len) {
  uint8_t want[256];
  const size_t n = unhex(expected, want);
  TEST_ASSERT_EQUAL_UINT(n, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, n);
}

static const uint8_t kNonce[16] = {0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
                                   0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf};

static void transport(uint8_t key[16]) {
  uint8_t shared[32];
  unhex("ccfc261f58193c98ca4ad4a53bbac6f0ee29bc4d48438090446908622ca79af6", shared);
  transport_key(shared, key);
}

void test_aes_fips197_appendix_c1() {
  uint8_t key[16], pt[16], ct[16];
  unhex("000102030405060708090a0b0c0d0e0f", key);
  unhex("00112233445566778899aabbccddeeff", pt);
  Aes128(key).encrypt(pt, ct);
  assert_hex("69c4e0d86a7b0430d8cdb78070b4c55a", ct, 16);
}

void test_cmac_rfc4493_examples() {
  uint8_t key[16], msg[64], mac[16];
  unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
  unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", msg);
  const Aes128 aes(key);
  aes_cmac(aes, msg, 0, mac);
  assert_hex("bb1d6929e95937287fa37d129b756746", mac, 16);
  aes_cmac(aes, msg, 16, mac);
  assert_hex("070a16b46b4d4144f79bdd9dd04a287c", mac, 16);
  aes_cmac(aes, msg, 40, mac);
  assert_hex("dfa66747de9ae63030ca32611497c827", mac, 16);
  aes_cmac(aes, msg, 64, mac);
  assert_hex("51f0bebf7e3b9d92fc49741779363cfe", mac, 16);
}

void test_sha256_standard_vectors() {
  uint8_t d[32];
  Sha256 h;
  h.finish(d);
  assert_hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", d, 32);
  h.update(reinterpret_cast<const uint8_t *>("abc"), 3);
  h.finish(d);
  assert_hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", d, 32);
  const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  h.update(reinterpret_cast<const uint8_t *>(two), strlen(two));
  h.finish(d);
  assert_hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", d, 32);
}

void test_sha256_split_updates_match_one() {
  uint8_t a[32], b[32], msg[200];
  for (int i = 0; i < 200; i++) msg[i] = static_cast<uint8_t>(i * 7);
  Sha256 h;
  h.update(msg, 200);
  h.finish(a);
  h.update(msg, 63);
  h.update(msg + 63, 1);
  h.update(msg + 64, 136);
  h.finish(b);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, b, 32);
}

void test_transport_key_from_shared_secret() {
  uint8_t key[16];
  transport(key);
  assert_hex("805b74aa87d8a23bfd03891f0ac13df9", key, 16);
}

void test_auth_digest_and_its_encryption_as_packet_one() {
  uint8_t key[16], netkey[16], digest[32], nonce[16];
  transport(key);
  for (int i = 0; i < 16; i++) netkey[i] = static_cast<uint8_t>(0x30 + i);
  auth_digest(netkey, 16, kNonce, key, digest);
  assert_hex("0ad17c9e6f51cf39ad089fab14b11a58c6c1a87925b4aa559f3b7819942808c9", digest, 32);

  uint8_t plain[38], cipher[64];
  unhex("0100000004020ad17c9e6f51cf39ad089fab14b11a58c6c1a87925b4aa559f3b7819942808c9", plain);
  outgoing_nonce(kNonce, 1, nonce);
  const size_t n = encrypt_then_mac(key, nonce, plain, sizeof plain, cipher, sizeof cipher);
  assert_hex("01000000697b9488d7ce5c53c8cc25ab03f3ab9d3a4620011e9beb65fbb576bb6d11e854"
             "645dfaa4321866ff2bdc7e9201ab762b1d31",
             cipher, n);
}

// Our App-form key as sent (test_protocol's vector), the same network and session keys; the
// expected digest is hashlib's over the concatenation.
void test_gateway_proof() {
  uint8_t key[16], netkey[16], ours[64], proof[32];
  transport(key);
  for (int i = 0; i < 16; i++) netkey[i] = static_cast<uint8_t>(0x30 + i);
  unhex("f39c58483add05d5eaba04735760165f469ea757ff5218081b3daa7c97935ad6"
        "8512c9e9fc33c5c307d55bf05567dbfd73e45775133aea2162df7253895e1850",
        ours);
  gateway_proof(netkey, 16, ours, key, proof);
  assert_hex("089983f961934de85d751147ee06c90398f30c8dd250244220fec56bb3c788b0", proof, 32);
}

void test_operation_packet_encrypted_with_counter_two() {
  uint8_t key[16], nonce[16], plain[15], cipher[64];
  transport(key);
  unhex("020000000728010100010c01000080", plain);
  outgoing_nonce(kNonce, 2, nonce);
  const size_t n = encrypt_then_mac(key, nonce, plain, sizeof plain, cipher, sizeof cipher);
  assert_hex("0200000045a8dba71969963f044fd4d1d7375750e0fc7f34407fa16e389be0", cipher, n);
}

void test_incoming_packet_decrypts_with_its_own_header_as_nonce() {
  uint8_t key[16], packet[64], nonce[16], body[64];
  transport(key);
  const size_t len = unhex("070000007db77f81573d157d87547bfa7d8727a7c8ac669a9e6e956fe2", packet);
  incoming_nonce(kNonce, packet, nonce);
  const int n = decrypt_and_verify(key, nonce, packet, len, body, sizeof body);
  TEST_ASSERT_GREATER_THAN(0, n);
  assert_hex("060c0310c8140210ff", body, static_cast<size_t>(n));
}

void test_a_tampered_packet_is_refused() {
  uint8_t key[16], packet[64], nonce[16], body[64];
  transport(key);
  const size_t len = unhex("070000007db77f81573d157d87547bfa7d8727a7c8ac669a9e6e956fe2", packet);
  incoming_nonce(kNonce, packet, nonce);
  packet[6] ^= 0x01;
  TEST_ASSERT_EQUAL_INT(-1, decrypt_and_verify(key, nonce, packet, len, body, sizeof body));
  packet[6] ^= 0x01;
  packet[len - 1] ^= 0x80;
  TEST_ASSERT_EQUAL_INT(-1, decrypt_and_verify(key, nonce, packet, len, body, sizeof body));
}

void test_short_inputs_are_refused_not_overrun() {
  uint8_t key[16] = {0}, nonce[16] = {0}, buf[64] = {0}, out[8];
  TEST_ASSERT_EQUAL_INT(-1, decrypt_and_verify(key, nonce, buf, 19, out, sizeof out));
  TEST_ASSERT_EQUAL_INT(-1, decrypt_and_verify(key, nonce, buf, 40, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT(0, encrypt_then_mac(key, nonce, buf, 3, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT(0, encrypt_then_mac(key, nonce, buf, 10, out, sizeof out));
}

void test_round_trip_across_several_ctr_blocks() {
  uint8_t key[16], nonce[16], plain[70], cipher[96], body[96];
  transport(key);
  for (int i = 0; i < 70; i++) plain[i] = static_cast<uint8_t>(i);
  outgoing_nonce(kNonce, 9, nonce);
  const size_t n = encrypt_then_mac(key, nonce, plain, sizeof plain, cipher, sizeof cipher);
  TEST_ASSERT_EQUAL_UINT(86, n);
  TEST_ASSERT_EQUAL_INT(66, decrypt_and_verify(key, nonce, cipher, n, body, sizeof body));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(plain + 4, body, 66);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_aes_fips197_appendix_c1);
  RUN_TEST(test_cmac_rfc4493_examples);
  RUN_TEST(test_sha256_standard_vectors);
  RUN_TEST(test_sha256_split_updates_match_one);
  RUN_TEST(test_transport_key_from_shared_secret);
  RUN_TEST(test_auth_digest_and_its_encryption_as_packet_one);
  RUN_TEST(test_gateway_proof);
  RUN_TEST(test_operation_packet_encrypted_with_counter_two);
  RUN_TEST(test_incoming_packet_decrypts_with_its_own_header_as_nonce);
  RUN_TEST(test_a_tampered_packet_is_refused);
  RUN_TEST(test_short_inputs_are_refused_not_overrun);
  RUN_TEST(test_round_trip_across_several_ctr_blocks);
  return UNITY_END();
}
