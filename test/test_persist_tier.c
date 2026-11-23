/*
 * Unity narrow proof for the T12L-7 tier system:
 *
 * D7 (persist record format): BIND records carry a tier byte at the
 * current payload version. The encoder always writes the byte; the
 * decoder always reads it and rejects out-of-range or missing values.
 * Pre-T12L-7 (legacy) payloads are rejected outright per the
 * project-wide no-backwards-compat stance.
 *
 * D3 (REPL install tier): install-library and install-user are
 * outside-parser tokens that reply with ok\n and set
 * runtime->install_tier (the per-runtime session tier). The session
 * tier is not a public runtime query (SPEC non-goal); the persisted
 * record tag is the downstream proof.
 */

#include "base_image.h"
#include "base_defs.h"
#include "code.h"
#include "compile.h"
#include "image.h"
#include "instruction.h"
#include "config.h"
#include "crc.h"
#include "lib_native.h"
#include "object.h"
#include "persist.h"
#include "persist_format.h"
#include "persist_payload.h"
#include "profile.h"
#include "platform.h"
#include "repl.h"
#include "runtime.h"
#include "slot.h"
#include "tagged.h"

#include "unity/unity.h"

/* SPEC D6 boot two-call sequence — declared via extern because persist.h is
 * not in T12L-7's files-in-scope list, matching the wipe-user pattern from
 * round 20. */
extern fr_err_t fr_persist_restore_library(fr_runtime_t *runtime);
extern fr_err_t fr_persist_restore_user(fr_runtime_t *runtime);

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* test-mixed.echo native: returns 7. Mirrors test/fixtures/test-mixed/native/
 * test_mixed.c so the kernel-layer round-trip can exercise the SPEC #10
 * fixture's L1-Frothy-calls-native call chain end to end. */
static fr_err_t test_mixed_echo(fr_runtime_t *runtime, const fr_tagged_t *args,
                                uint8_t arg_count, fr_tagged_t *out) {
  (void)runtime;
  (void)args;
  (void)arg_count;
  return fr_tagged_encode_int(7, out);
}

const fr_lib_native_def_t fr_lib_natives[] = {
    {"test-mixed.echo", test_mixed_echo, 0},
};
const uint16_t fr_lib_natives_count = 1;

/* Mirror persist_payload.c's enum so a public test can shape the bytes. */
#define FR_TEST_TIER_PAYLOAD_VERSION 6
#define FR_TEST_TIER_PAYLOAD_VERSION_LEGACY 5

#define FR_TEST_TIER_RECORD_CODE 1
#define FR_TEST_TIER_RECORD_BIND 2
#define FR_TEST_TIER_RECORD_NAME 3
#define FR_TEST_TIER_RECORD_RESERVED_NAME 9
#define FR_TEST_TIER_RECORD_END 0xff
#define FR_TEST_TIER_VALUE_NIL 0
#define FR_TEST_TIER_VALUE_FALSE 1
#define FR_TEST_TIER_VALUE_TRUE 2
#define FR_TEST_TIER_VALUE_INT 3
#define FR_TEST_TIER_VALUE_CODE 4
#define FR_TEST_TIER_VALUE_NATIVE 5
#define FR_TEST_TIER_VALUE_OBJECT 6
#define FR_TEST_TIER_LIBRARY 1
#define FR_TEST_TIER_USER 2

#define FR_TEST_TIER_SLOT                                                     \
  ((fr_slot_id_t)FR_SLOT_BOARD_LOCAL_BASE)

static void write_u16_le(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xff);
  p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void write_int_le(uint8_t *p, fr_int_t v) {
  p[0] = (uint8_t)((uint32_t)(int32_t)v & 0xff);
  p[1] = (uint8_t)(((uint32_t)(int32_t)v >> 8) & 0xff);
  p[2] = (uint8_t)(((uint32_t)(int32_t)v >> 16) & 0xff);
  p[3] = (uint8_t)(((uint32_t)(int32_t)v >> 24) & 0xff);
}

#define FR_TEST_TIER_INT_BYTES 4
/* magic 4 + version 1 + BIND tag 1 + slot 2 + tier 1 + value_kind 1 + int N + END 1. */
#define FR_TEST_TIER_PAYLOAD_LEN ((uint16_t)(11 + FR_TEST_TIER_INT_BYTES))
#define FR_TEST_TIER_LEGACY_LEN ((uint16_t)(FR_TEST_TIER_PAYLOAD_LEN - 1))

static void build_current_bind(uint8_t *out, uint8_t tier, fr_int_t value) {
  uint8_t *p = out;
  *p++ = 'F';
  *p++ = 'R';
  *p++ = 'P';
  *p++ = 'O';
  *p++ = FR_TEST_TIER_PAYLOAD_VERSION;
  *p++ = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(p, FR_TEST_TIER_SLOT);
  p += 2;
  *p++ = tier;
  *p++ = FR_TEST_TIER_VALUE_INT;
  write_int_le(p, value);
  p += FR_TEST_TIER_INT_BYTES;
  *p++ = FR_TEST_TIER_RECORD_END;
}

static void build_legacy_bind(uint8_t *out, fr_int_t value) {
  uint8_t *p = out;
  *p++ = 'F';
  *p++ = 'R';
  *p++ = 'P';
  *p++ = 'O';
  *p++ = FR_TEST_TIER_PAYLOAD_VERSION_LEGACY;
  *p++ = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(p, FR_TEST_TIER_SLOT);
  p += 2;
  *p++ = FR_TEST_TIER_VALUE_INT;
  write_int_le(p, value);
  p += FR_TEST_TIER_INT_BYTES;
  *p++ = FR_TEST_TIER_RECORD_END;
}

/* magic 4 + version 1 + BIND 1 + slot 2 = 8; the tier byte sits here. */
#define FR_TEST_TIER_BYTE_OFFSET 8

static fr_err_t test_persist_commit_image(const uint8_t *image,
                                          uint16_t image_length) {
  fr_err_t err = FR_OK;

  if (image == NULL) {
    return FR_ERR_INVALID;
  }
  if (image_length < FR_PERSIST_HEADER_BYTES) {
    return FR_ERR_CORRUPT;
  }
  err = fr_platform_persist_stream_begin();
  if (err != FR_OK) {
    return err;
  }
  err = fr_platform_persist_stream_write(
      &image[FR_PERSIST_HEADER_BYTES],
      (uint16_t)(image_length - FR_PERSIST_HEADER_BYTES));
  if (err == FR_OK) {
    err = fr_platform_persist_stream_finalize(image);
  }
  if (err != FR_OK) {
    fr_platform_persist_stream_abort();
  }
  return err;
}

/* Tests that need storage to already contain L1 records seed it directly.
 * The runtime passed in is whatever the caller has set up; this helper
 * encodes that runtime's overlay state via the public encoder, wraps it in
 * a valid envelope, then commits it through the platform durability seam. */
static void seed_persist_from_runtime(fr_runtime_t *runtime) {
  uint8_t image[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t payload_length = 0;
  uint16_t image_length = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(runtime, payload,
                                                     (uint16_t)sizeof(payload),
                                                     &payload_length));
  memcpy(&image[FR_PERSIST_HEADER_BYTES], payload, payload_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               image, payload_length,
                               fr_crc32(payload, payload_length)));
  image_length = (uint16_t)(FR_PERSIST_HEADER_BYTES + payload_length);
  TEST_ASSERT_EQUAL(FR_OK, test_persist_commit_image(image, image_length));
}

static void replace_persist_from_runtime(fr_runtime_t *runtime) {
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save_full(runtime));
}

static void read_committed_payload(uint8_t *header, uint8_t *payload,
                                   uint16_t *out_payload_length) {
  uint8_t image[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t image_length = 0;
  fr_persist_format_info_t info = {0};

  TEST_ASSERT_NOT_NULL(payload);
  TEST_ASSERT_NOT_NULL(out_payload_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_platform_persist_read(
                               image, (uint16_t)sizeof(image), &image_length,
                               0));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_validate(image, image_length,
                                                      &info));
  if (header != NULL) {
    memcpy(header, image, FR_PERSIST_HEADER_BYTES);
  }
  memcpy(payload, &image[FR_PERSIST_HEADER_BYTES], info.payload_length);
  *out_payload_length = info.payload_length;
}

static fr_runtime_t s_runtime;

/* A restart: a fresh runtime, then the two-call boot mount. A save keeps
 * the library records of the mounted image, so a test that saves after a
 * reset must mount first (ADR 0090). */
static void tier_boot(void) {
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
}

void setUp(void) {
  fr_platform_persist_clear();
  /* T12L-7 D3: install tier is per-runtime. setUp resets to user so
     encode-side tests read a known starting tier; install-* tests flip
     it via fr_repl_eval_line. */
  s_runtime.install_tier = FR_INSTALL_TIER_USER;
}
void tearDown(void) {}

static void test_current_payload_accepts_user_tier(void) {
  uint8_t payload[FR_TEST_TIER_PAYLOAD_LEN];
  fr_tagged_t tagged = 0;
  fr_int_t decoded = 0;

  build_current_bind(payload, FR_TEST_TIER_USER, 11);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_restore(&s_runtime, payload,
                                                      FR_TEST_TIER_PAYLOAD_LEN));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, FR_TEST_TIER_SLOT, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &decoded));
  TEST_ASSERT_EQUAL(11, decoded);
}

static void test_current_payload_accepts_library_tier(void) {
  uint8_t payload[FR_TEST_TIER_PAYLOAD_LEN];
  fr_tagged_t tagged = 0;
  fr_int_t decoded = 0;

  build_current_bind(payload, FR_TEST_TIER_LIBRARY, 12);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_restore(&s_runtime, payload,
                                                      FR_TEST_TIER_PAYLOAD_LEN));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, FR_TEST_TIER_SLOT, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &decoded));
  TEST_ASSERT_EQUAL(12, decoded);
}

static void test_current_payload_rejects_tier_zero(void) {
  uint8_t payload[FR_TEST_TIER_PAYLOAD_LEN];

  build_current_bind(payload, 0, 0);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, payload,
                                               FR_TEST_TIER_PAYLOAD_LEN));
}

static void test_current_payload_rejects_out_of_range_tier(void) {
  uint8_t payload[FR_TEST_TIER_PAYLOAD_LEN];

  build_current_bind(payload, 3, 0);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, payload,
                                               FR_TEST_TIER_PAYLOAD_LEN));
}

/* Drop the trailing END after the truncated tier slot so the decoder runs
 * out of bytes mid-bind rather than walking the value bytes as a new record. */
static void test_current_payload_rejects_missing_tier(void) {
  uint8_t payload[8];
  uint8_t *p = payload;
  *p++ = 'F';
  *p++ = 'R';
  *p++ = 'P';
  *p++ = 'O';
  *p++ = FR_TEST_TIER_PAYLOAD_VERSION;
  *p++ = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(p, FR_TEST_TIER_SLOT);

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, payload,
                                               (uint16_t)sizeof(payload)));
}

/* T12L-7 D7: project policy is no backwards compatibility. A pre-T12L-7
   payload (version byte FR_TEST_TIER_PAYLOAD_VERSION_LEGACY) is rejected
   by the version check at fr_persist_payload_restore — there is no
   "untagged defaults to user" fallback. */
static void test_legacy_payload_rejected(void) {
  uint8_t payload[FR_TEST_TIER_LEGACY_LEN];

  build_legacy_bind(payload, 13);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, payload,
                                               FR_TEST_TIER_LEGACY_LEN));
}

/* The encoder must emit the tier byte for every overlay slot. With one
 * int-bound slot and no objects, the encoded payload is byte-identical to a
 * single current-version BIND with tier USER: dropping the writer at
 * src/persist_payload.c:1172 shortens encoded_len by one and shifts value_kind
 * into the tier position, so both assertions fail. */
static void test_encoder_emits_tier_byte_for_overlay_bind(void) {
  uint8_t source[FR_TEST_TIER_PAYLOAD_LEN];
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;

  build_current_bind(source, FR_TEST_TIER_USER, 17);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_restore(&s_runtime, source,
                                                      FR_TEST_TIER_PAYLOAD_LEN));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));
  TEST_ASSERT_EQUAL(FR_TEST_TIER_PAYLOAD_LEN, encoded_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(source, encoded, FR_TEST_TIER_PAYLOAD_LEN);
}

/* install-library only marks slots installed under it; a pre-existing user
 * slot keeps its tier across the flip. Without the per-slot table this
 * test fails because the encoder reads back the new global tier. */
static void test_install_library_does_not_relabel_existing_user_slot(void) {
  uint8_t source[FR_TEST_TIER_PAYLOAD_LEN];
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  build_current_bind(source, FR_TEST_TIER_USER, 21);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_restore(&s_runtime, source,
                                                      FR_TEST_TIER_PAYLOAD_LEN));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));
  TEST_ASSERT_EQUAL(FR_TEST_TIER_PAYLOAD_LEN, encoded_len);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_USER, encoded[FR_TEST_TIER_BYTE_OFFSET]);
}

/* `lib_word is 5` is a literal definition; compile.c emits one slot_init and
 * no code objects, so the encoder writes magic + version + one BIND for the
 * new slot. The BIND tag sits at offset 5 and the tier byte at offset 8. The
 * REPL stamp at fr_overlay_apply must have written FR_TEST_TIER_LIBRARY into
 * the per-slot table for the new slot. */
static void test_install_library_stamps_new_overlay_slot(void) {
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));
  TEST_ASSERT_GREATER_THAN(FR_TEST_TIER_BYTE_OFFSET, encoded_len);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_RECORD_BIND, encoded[5]);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_LIBRARY, encoded[FR_TEST_TIER_BYTE_OFFSET]);
}

/* Two definitions across an install-library / install-user split. Slot ids
 * allocate in source order, so the encoder's slot loop writes lib_word's BIND
 * first at offset 5; usr_word's BIND follows immediately. value_kind = INT
 * gives the int-bytes value width. The per-slot table must keep lib_word's
 * LIBRARY tier intact after install-user flips the current tier back. */
static void test_install_user_after_library_keeps_library_slot(void) {
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];
  uint16_t lib_bind = 5;
  uint16_t usr_bind = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));

  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_RECORD_BIND, encoded[lib_bind]);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_LIBRARY, encoded[lib_bind + 3]);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_VALUE_INT, encoded[lib_bind + 4]);
  usr_bind = (uint16_t)(lib_bind + 5 + FR_TEST_TIER_INT_BYTES);
  TEST_ASSERT_GREATER_THAN(usr_bind + 4, encoded_len);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_RECORD_BIND, encoded[usr_bind]);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_USER, encoded[usr_bind + 3]);
}

/* Walk the encoded payload past CODE records and through BIND records to find
 * the tier byte for a specific slot. Returns -1 if the slot has no BIND or the
 * payload is malformed for any of CODE/BIND/NAME. NAME records mark the end of
 * the BIND section in fr_persist_payload_encode. */
static int find_bind_tier_for_slot(const uint8_t *encoded, uint16_t len,
                                   fr_slot_id_t target_slot) {
  uint16_t i = 5;
  while (i < len) {
    uint8_t tag = encoded[i];

    if (tag == FR_TEST_TIER_RECORD_END) {
      return -1;
    }
    if (tag == FR_TEST_TIER_RECORD_CODE) {
      uint16_t length = 0;

      if ((uint16_t)(i + 5) > len) {
        return -1;
      }
      length = (uint16_t)encoded[i + 3] | ((uint16_t)encoded[i + 4] << 8);
      i = (uint16_t)(i + 5 + length);
      /* v6: a u16 name-run length and that many name bytes follow the code. */
      if ((uint16_t)(i + 2) > len) {
        return -1;
      }
      length = (uint16_t)encoded[i] | ((uint16_t)encoded[i + 1] << 8);
      i = (uint16_t)(i + 2 + length);
      continue;
    }
    if (tag == FR_TEST_TIER_RECORD_BIND) {
      uint16_t slot = 0;
      uint8_t tier = 0;
      uint8_t value_kind = 0;

      if ((uint16_t)(i + 5) > len) {
        return -1;
      }
      slot = (uint16_t)encoded[i + 1] | ((uint16_t)encoded[i + 2] << 8);
      tier = encoded[i + 3];
      value_kind = encoded[i + 4];
      if (slot == target_slot) {
        return (int)tier;
      }
      i = (uint16_t)(i + 5);
      switch (value_kind) {
      case FR_TEST_TIER_VALUE_NIL:
      case FR_TEST_TIER_VALUE_FALSE:
      case FR_TEST_TIER_VALUE_TRUE:
        break;
      case FR_TEST_TIER_VALUE_INT:
        i = (uint16_t)(i + FR_TEST_TIER_INT_BYTES);
        break;
      case FR_TEST_TIER_VALUE_CODE:
      case FR_TEST_TIER_VALUE_NATIVE:
      case FR_TEST_TIER_VALUE_OBJECT:
        i = (uint16_t)(i + 2);
        break;
      default:
        return -1;
      }
      continue;
    }
    return -1;
  }
  return -1;
}

/* `lib_word is helper:` routes through fr_compile_value_binding_for_runtime +
 * fr_repl_eval_value_binding (the RHS is a CALL), not the overlay-apply path.
 * Without the stamp_slot call in that branch, the encoder would default the
 * lib_word tier byte to USER; the LIBRARY assertion here fails. helper itself
 * comes from the overlay-apply path, which already stamps. */
static void test_install_library_stamps_value_binding_slot(void) {
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t helper_slot = 0;
  fr_slot_id_t lib_word_slot = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "helper is fn [ 99 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is helper:",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "helper", &helper_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_word_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_LIBRARY,
                        find_bind_tier_for_slot(encoded, encoded_len,
                                                helper_slot));
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_LIBRARY,
                        find_bind_tier_for_slot(encoded, encoded_len,
                                                lib_word_slot));
}

/* Acceptance #11: wipe-user clears L2 records and keeps L1. The library word
 * `lib_word` is installed under install-library; the user word `usr_word` is
 * installed under install-user. After `wipe-user`, fr_slot_id_for_name still
 * resolves lib_word and no longer resolves usr_word; the re-encoded payload
 * still carries lib_word's LIBRARY BIND and no longer carries usr_word's. */
static void test_wipe_user_preserves_library_word(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  uint8_t encoded[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t encoded_len = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "wipe-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_slot));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, encoded,
                                                     (uint16_t)sizeof(encoded),
                                                     &encoded_len));
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_LIBRARY,
                        find_bind_tier_for_slot(encoded, encoded_len,
                                                lib_slot));
  TEST_ASSERT_EQUAL_INT(-1,
                        find_bind_tier_for_slot(encoded, encoded_len,
                                                usr_slot));
}


/* Acceptance #5: save reads the existing payload's L1 records from NVS,
 * encodes the runtime's L2 records, and writes the merged payload. L1 bytes
 * persist byte-for-byte across save. The pre-#5 implementation encoded the
 * runtime overlay as a single fresh payload — that path doesn't consult NVS,
 * so a save with no L1 in the runtime would produce a payload with no L1
 * BIND. This test seeds the committed image with L1-only bytes, then sets up
 * a runtime that has only L2 and calls save. The L1 record bytes in the new
 * committed payload must equal the L1 record bytes in the seed. */
static void test_save_preserves_library_records_from_nvs(void) {
  uint8_t l1_only_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t saved_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t l1_payload_length = 0;
  uint16_t saved_length = 0;
  uint16_t l1_records_length = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  /* Capture the L1-only payload bytes so we can compare them later. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, l1_only_payload,
                                                     (uint16_t)sizeof(l1_only_payload),
                                                     &l1_payload_length));

  /* Seed the committed image with the L1-only payload + a valid header. */
  seed_persist_from_runtime(&s_runtime);

  /* Restart on the seeded image, then add L2 -- the save copies the L1
   * records of the mounted image byte for byte. */
  tier_boot();
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  /* Save reads the committed payload, extracts the L1 records (BIND + NAME
   * for lib_word), and writes them as the prefix of the new payload. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  read_committed_payload(NULL, saved_payload, &saved_length);

  /* L1-only payload layout: magic+version(5) + L1 records + END(1).
   * The L1 record bytes are at [5 .. l1_payload_length - 2]. The new save
   * payload starts with magic+version(5) + the same L1 record bytes (the
   * extract step is a deterministic re-encode), then L2 records, then END.
   * Therefore saved_payload[5 .. 5 + l1_records_length - 1] equals
   * l1_only_payload[5 .. 5 + l1_records_length - 1]. */
  TEST_ASSERT_GREATER_OR_EQUAL(7, l1_payload_length);
  l1_records_length = (uint16_t)(l1_payload_length - 6);
  TEST_ASSERT_GREATER_THAN((uint16_t)(5 + l1_records_length), saved_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(&l1_only_payload[5], &saved_payload[5],
                                l1_records_length);
}

/* Acceptance #5 — VALUE_CODE case. A library word with a fn body produces an
 * L1 BIND of VALUE_CODE plus the CODE record it references. The R42 extract
 * implementation rejected VALUE_CODE / VALUE_OBJECT L1 BINDs outright with
 * FR_ERR_UNSUPPORTED, so this exact sequence (install lib word with body,
 * install user word, save) caused fr_persist_save to fail. SPEC D5 demands
 * L1 NVS bytes survive save unchanged regardless of value_kind. The new
 * extract walks the L1 BIND -> CODE closure (and PUSH_CODE_ID / PUSH_OBJECT_ID
 * operands within those bodies) and re-emits each record byte-verbatim from
 * the decoded source, so the L1 region in the saved payload byte-equals the
 * L1 region the install-library encode produced. */
static void test_save_preserves_library_code_word_from_nvs(void) {
  uint8_t l1_only_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t saved_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t l1_payload_length = 0;
  uint16_t saved_length = 0;
  uint16_t l1_records_length = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_thunk is fn [ 99 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, l1_only_payload,
                                                     (uint16_t)sizeof(l1_only_payload),
                                                     &l1_payload_length));
  seed_persist_from_runtime(&s_runtime);

  tier_boot();
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  /* Under R42 this returns FR_ERR_UNSUPPORTED because extract_library_records
   * refuses VALUE_CODE L1 BINDs. The new extract walks the closure (CODE 0
   * here, the fn body), so save succeeds and the L1 region survives. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  read_committed_payload(NULL, saved_payload, &saved_length);

  TEST_ASSERT_GREATER_OR_EQUAL(7, l1_payload_length);
  l1_records_length = (uint16_t)(l1_payload_length - 6);
  TEST_ASSERT_GREATER_THAN((uint16_t)(5 + l1_records_length), saved_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(&l1_only_payload[5], &saved_payload[5],
                                l1_records_length);
}

#if FR_FEATURE_TEXT
/* Acceptance #5 — text-bearing fn body. A library word whose body pushes a
 * text literal produces, on the wire, a TEXT record before the CODE record
 * that references it (the install encoder walks PUSH_OBJECT_ID operands
 * first, so the TEXT lands ahead of its parent CODE). The R44 extract
 * grouped all L1 CODEs ahead of all L1 TEXTs, reordering those bytes; this
 * test fails against that grouping and passes against the source-order
 * walker because the saved L1 prefix byte-equals the input L1 region only
 * when TEXT comes before CODE just like the input. */
static void test_save_preserves_library_text_in_code_from_nvs(void) {
  uint8_t l1_only_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t saved_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t l1_payload_length = 0;
  uint16_t saved_length = 0;
  uint16_t l1_records_length = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime,
                                      "lib_text is fn [ \"lib-hello\" ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, l1_only_payload,
                                                     (uint16_t)sizeof(l1_only_payload),
                                                     &l1_payload_length));
  seed_persist_from_runtime(&s_runtime);

  tier_boot();
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  read_committed_payload(NULL, saved_payload, &saved_length);

  /* L1 record region is the source payload minus magic+version (5) and END
   * (1). saved_payload's L1 prefix sits at offset 5 (after its own
   * magic+version) and must byte-equal the input's L1 region. The new test
   * exercises the TEXT-before-CODE interleaving the encoder produces. */
  TEST_ASSERT_GREATER_OR_EQUAL(7, l1_payload_length);
  l1_records_length = (uint16_t)(l1_payload_length - 6);
  TEST_ASSERT_GREATER_THAN((uint16_t)(5 + l1_records_length), saved_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(&l1_only_payload[5], &saved_payload[5],
                                l1_records_length);
}
#endif

/* The old image holds a user redefinition of the library word, so its slot
 * has a library BIND and a user BIND. The extractor keeps only the library
 * records: exactly the records of the image before the redefinition
 * (ADR 0091). */
static void test_save_stream_matches_staged_l1_reference(void) {
  uint8_t library_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t old_header[FR_PERSIST_HEADER_BYTES];
  uint8_t old_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t prefix[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t expected_image[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t saved_image[FR_PROFILE_PERSISTENCE_BYTES];
  fr_persist_format_info_t old_info = {0};
  uint16_t library_length = 0;
  uint16_t old_length = 0;
  uint16_t prefix_length = 0;
  uint16_t expected_payload_length = 0;
  uint16_t expected_image_length = 0;
  uint16_t saved_payload_length = 0;
  uint16_t saved_image_length = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_thunk is fn [ 99 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  read_committed_payload(NULL, library_payload, &library_length);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_thunk is fn [ 5 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  read_committed_payload(old_header, old_payload, &old_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_read_header(old_header, &old_info));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_extract_library_records(
                               old_payload, old_length, prefix,
                               (uint16_t)sizeof(prefix), &prefix_length));
  /* Magic and version (5 bytes) and END (1 byte) are not records. */
  TEST_ASSERT_EQUAL_UINT16(library_length - 6u, prefix_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(&library_payload[5], prefix, prefix_length);

  tier_boot();
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is fn [ 7 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_save_encode(
                               &s_runtime, prefix, prefix_length,
                               &expected_image[FR_PERSIST_HEADER_BYTES],
                               (uint16_t)(sizeof(expected_image) -
                                          FR_PERSIST_HEADER_BYTES),
                               &expected_payload_length));
  TEST_ASSERT_EQUAL(
      FR_OK, fr_persist_format_build_header(
                 expected_image, expected_payload_length,
                 fr_crc32(&expected_image[FR_PERSIST_HEADER_BYTES],
                          expected_payload_length)));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_persist_format_stamp_generation(
                        expected_image, old_info.backend_generation + 1u));
  expected_image_length =
      (uint16_t)(FR_PERSIST_HEADER_BYTES + expected_payload_length);

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  read_committed_payload(saved_image, &saved_image[FR_PERSIST_HEADER_BYTES],
                         &saved_payload_length);
  saved_image_length =
      (uint16_t)(FR_PERSIST_HEADER_BYTES + saved_payload_length);

  TEST_ASSERT_EQUAL(expected_image_length, saved_image_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_image, saved_image,
                                expected_image_length);
}

/* Acceptance #10: SPEC's save + reset + restore round-trip with the
 * mixed-demo fixture's exact names and call chain. `test-mixed.echo`
 * is the L0 library native (returns 7, mirroring
 * test/fixtures/test-mixed/native/test_mixed.c). `test-mixed.report`
 * is the L1 Frothy word whose body calls the native — the same shape
 * as `to test-mixed.report [ test-mixed.echo: ]` in
 * test/fixtures/test-mixed/lib.fr. `demo` is the L2 word whose body
 * calls the L1 word — the same shape as `to demo [ test-mixed.report: ]`
 * in test/fixtures/projects/mixed-demo/main.fr. The result of `demo:`
 * is 7 by chaining L2 → L1 → L0 native.
 *
 * The round-trip: install library word + install user word + save L2 +
 * reset runtime + boot L1 restore + public L2 restore + call each word
 * via fr_repl_eval_line. After public restore, both fr_slot_id_for_name
 * resolutions return valid slots and the two eval calls produce
 * "7\nok\n" — the SPEC acceptance text in code.
 *
 * Regressions this catches:
 *   - install-library does not auto-save (pre-R54): the L1 CODE/BIND
 *     never reaches NVS, so restore_library installs nothing and
 *     fr_slot_id_for_name("test-mixed.report") returns FR_ERR_NOT_FOUND.
 *   - save erases L1 bytes from NVS (pre-R42 full re-encode where
 *     runtime L1 is empty): the L1 pass finds no library records, same
 *     downstream miss.
 *   - save skips L2: demo does not return after public restore.
 *   - boot L1 pass binds slots but does not install L1 names (the R39
 *     finding before R40): test-mixed.report has a slot yet
 *     fr_slot_id_for_name misses it.
 *   - public restore does not install L2 names: same failure mode for
 *     demo.
 *   - L1 CODE body's CALL operand drifts off the native slot: the L1
 *     call yields something other than "7\nok\n".
 *   - L2 CODE body's CALL operand drifts off its L1 slot (slot-id
 *     instability across reset/restore_library): demo errors or yields
 *     a different value than "7\nok\n". */
static void test_save_restore_round_trip_preserves_both_tiers(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  fr_slot_id_t resolved = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));

  /* L1 fn body calls the test-mixed.echo native (L0 → 7). R54's auto-save
   * during install-library + the L1-mode compile path commits the L1
   * image to NVS as it is typed. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime,
                                      "test-mixed.report is fn [ test-mixed.echo: ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "test-mixed.report",
                                        &lib_slot));

  /* L2 fn body calls the L1 word — the SPEC #10 call shape: demo →
   * test-mixed.report → test-mixed.echo native. Explicit save below
   * commits L2 to NVS. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime,
                                      "demo is fn [ test-mixed.report: ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "demo", &usr_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  /* Reset: model a power cycle. fr_base_image_install drops the whole
   * overlay + name table by replacing the runtime with a freshly-initialised
   * one, so neither installed name resolves until restore brings it back. */
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "test-mixed.report",
                                        &resolved));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "demo", &resolved));

  /* Boot L1 pass — SPEC D6 step 4. Library Frothy returns before user
   * Frothy; test-mixed.report becomes resolvable and callable, demo
   * does not yet. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "test-mixed.report",
                                        &resolved));
  TEST_ASSERT_EQUAL(lib_slot, resolved);
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "demo", &resolved));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "test-mixed.report:",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("7\nok\n", repl_out);

  /* Public restore — SPEC D5: brings L2 back from NVS, leaves L1 the boot
   * pass installed alone. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "test-mixed.report",
                                        &resolved));
  TEST_ASSERT_EQUAL(lib_slot, resolved);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "demo", &resolved));
  TEST_ASSERT_EQUAL(usr_slot, resolved);

  /* SPEC #10: calling each via fr_repl_eval_line succeeds. test-mixed.report:
   * runs the L1 body, which calls test-mixed.echo (native → 7). demo: runs
   * the L2 body, which calls test-mixed.report — the restored L2 CODE's
   * CALL operand has to land on the restored L1 slot, the restored L1
   * CODE's CALL operand has to land on the native slot, and the native
   * has to return 7. Anything weaker than "7\nok\n" here fails. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "test-mixed.report:",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("7\nok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "demo:", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("7\nok\n", repl_out);
}

/* SPEC D5 / acceptance #6: the public `restore` word applies only L2
 * records from NVS, leaving runtime L1 alone. A FULL restore (pre-R46
 * behavior) would reset the runtime and replay both tiers, overwriting any
 * runtime L1 mutation; the SPEC says boot owns L1 and `restore` must not
 * undo whatever L1 state is currently live.
 *
 * The test installs lib_word (L1) and usr_word (L2), snapshots into NVS,
 * mutates lib_word in runtime to a value not present in NVS, mutates
 * usr_word in runtime to a value not present in NVS, then calls
 * fr_persist_restore. After restore: lib_word in runtime keeps the mutated
 * value (restore did not touch L1); usr_word in runtime is back to the NVS
 * value (restore did replace L2). This sequence fails against the pre-R46
 * FULL-restore implementation — that path resets and re-applies both
 * tiers, so lib_word would drop to 5. */
static void test_restore_preserves_runtime_library_tier(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  fr_tagged_t mutated_lib = 0;
  fr_tagged_t mutated_usr = 0;
  fr_tagged_t restored_lib = 0;
  fr_tagged_t restored_usr = 0;
  fr_int_t lib_val = 0;
  fr_int_t usr_val = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));

  /* R54 made install-library + the L1-mode compile path auto-save the
   * runtime to NVS so library replacement persists across a power cycle.
   * The seed below models a single both-tier save and replaces the in-session
   * auto-saves so that it is the only valid image the public restore can pick. */
  replace_persist_from_runtime(&s_runtime);

  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_encode_int(99, &mutated_lib));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_write(&s_runtime, lib_slot, mutated_lib));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_encode_int(13, &mutated_usr));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_write(&s_runtime, usr_slot, mutated_usr));

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore(&s_runtime));

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, lib_slot, &restored_lib));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(restored_lib, &lib_val));
  TEST_ASSERT_EQUAL(99, lib_val);

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, usr_slot, &restored_usr));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(restored_usr, &usr_val));
  TEST_ASSERT_EQUAL(7, usr_val);
}

/* SPEC D5 / acceptance #6: the public `restore` word brings L2 back from
 * NVS without touching L1 — including L1's CODE / TEXT / object records.
 * The boot pipeline installed those once; restore must not install them a
 * second time, or the runtime's code table fills up across save/restore
 * cycles. The test installs a code-bearing library word (one L1 CODE
 * record) plus an int-valued user word (an L2 VALUE_INT BIND, no L2
 * resources), runs the full boot pair, snapshots the code count, then
 * calls public restore. The L2 closure of resources here is empty (the
 * L2 bind references no CODE / object), so a SPEC-conformant restore
 * installs nothing and code.count stays put. The pre-R50 full-payload
 * install path would re-emit the L1 thunk's CODE here and grow code.count
 * by one — the assertion below catches that regression. */
static void test_restore_does_not_reinstall_library_resources(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  uint16_t code_count_after_boot = 0;
  fr_tagged_t tagged = 0;
  fr_int_t value = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_thunk is fn [ 99 ]",
                                      repl_out, (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  /* Seed the committed image with the L1-only image install-library will
   * eventually write itself (#9). Save below reads it to preserve L1 bytes
   * forward. */
  seed_persist_from_runtime(&s_runtime);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_thunk", &lib_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
  code_count_after_boot = s_runtime.code.count;

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore(&s_runtime));
  TEST_ASSERT_EQUAL(code_count_after_boot, s_runtime.code.count);

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, usr_slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(7, value);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_thunk", repl_out,
                                      (uint16_t)sizeof(repl_out)));
}

/* D6 boot restore order: when a single payload carries BINDs in both tiers,
 * the L1 pass must run before the L2 pass so user code wakes up with the
 * library it references already installed. The wire payload encodes two
 * BINDs against the same slot in [tier=USER value=99, tier=LIBRARY value=11]
 * order; only an L1-before-L2 restore leaves the L2 value (99) winning. The
 * pre-D6 single-pass loop walks payload order and would leave the slot at
 * the L1 value (11). */
static void test_boot_restore_applies_library_before_user(void) {
  /* magic 4 + version 1 + BIND header bytes (5) + int payload (N) per
   * record, two BINDs, then END 1. */
  uint8_t payload[(uint16_t)(4 + 1 + 2 * (5 + FR_TEST_TIER_INT_BYTES) + 1)];
  uint8_t *p = payload;
  fr_tagged_t tagged = 0;
  fr_int_t decoded = 0;

  *p++ = 'F';
  *p++ = 'R';
  *p++ = 'P';
  *p++ = 'O';
  *p++ = FR_TEST_TIER_PAYLOAD_VERSION;
  *p++ = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(p, FR_TEST_TIER_SLOT);
  p += 2;
  *p++ = FR_TEST_TIER_USER;
  *p++ = FR_TEST_TIER_VALUE_INT;
  write_int_le(p, 99);
  p += FR_TEST_TIER_INT_BYTES;
  *p++ = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(p, FR_TEST_TIER_SLOT);
  p += 2;
  *p++ = FR_TEST_TIER_LIBRARY;
  *p++ = FR_TEST_TIER_VALUE_INT;
  write_int_le(p, 11);
  p += FR_TEST_TIER_INT_BYTES;
  *p++ = FR_TEST_TIER_RECORD_END;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_persist_payload_restore(&s_runtime, payload,
                                               (uint16_t)sizeof(payload)));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_read(&s_runtime, FR_TEST_TIER_SLOT, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &decoded));
  TEST_ASSERT_EQUAL(99, decoded);
}

static void build_both_tiers_image(fr_runtime_t *runtime, const char *user_line,
                                   uint8_t *image, uint16_t *out_length) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  uint8_t payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t payload_length = 0;

  TEST_ASSERT_NOT_NULL(image);
  TEST_ASSERT_NOT_NULL(out_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_repl_eval_line(runtime, user_line, repl_out,
                                             (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(runtime, payload,
                                                     (uint16_t)sizeof(payload),
                                                     &payload_length));
  memcpy(&image[FR_PERSIST_HEADER_BYTES], payload, payload_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               image, payload_length,
                               fr_crc32(payload, payload_length)));
  *out_length = (uint16_t)(FR_PERSIST_HEADER_BYTES + payload_length);
}

static void seed_both_tiers_with_user_line(fr_runtime_t *runtime,
                                           const char *user_line) {
  uint8_t image[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t image_length = 0;

  build_both_tiers_image(runtime, user_line, image, &image_length);
  TEST_ASSERT_EQUAL(FR_OK, test_persist_commit_image(image, image_length));
}

static void test_boot_restore_user_uses_pinned_library_image(void) {
  fr_runtime_t alternate;
  uint8_t alternate_image[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t alternate_image_length = 0;
  fr_slot_id_t usr_slot = 0;
  fr_tagged_t tagged = 0;
  fr_int_t value = 0;

  build_both_tiers_image(&alternate, "usr_word is 99", alternate_image,
                         &alternate_image_length);
  fr_platform_persist_clear();
  seed_both_tiers_with_user_line(&s_runtime, "usr_word is 7");

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));

  TEST_ASSERT_EQUAL(FR_OK, test_persist_commit_image(alternate_image,
                                                     alternate_image_length));

  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, usr_slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(7, value);
}

/* SPEC D6 boot-call layer: the kernel runs the L1 restore and the L2
 * restore as two distinct calls; user definitions only land after the
 * library tier is in place. This test exercises the public NVS-level pair
 * (fr_persist_restore_library / fr_persist_restore_user) the boot pipeline
 * in fr_repl_startup_restore_and_boot uses, and asserts the intermediate
 * state between the two calls. A single-call FULL restore would not show
 * the lib-overlay / no-user-overlay intermediate state. */
static void test_boot_two_call_applies_library_before_user(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  fr_tagged_t tagged = 0;
  fr_int_t value = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  /* D5: save writes only L2 from runtime; L1 enters storage via
   * install-library (acceptance #9). Seed the committed image with L1-only
   * bytes so save can preserve them forward into the merged save the boot
   * pipeline reads back below. */
  seed_persist_from_runtime(&s_runtime);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, lib_slot));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, usr_slot));

  /* L1 pass: SPEC D6 "library Frothy definitions compile and install."
   * Install means name-bound, not just slot-written — between the L1 and
   * L2 passes the library word must resolve via fr_slot_id_for_name so
   * the L2 pass (and any L2 definition) can reference it. A regression
   * that defers all name binding to the L2 pass would leave the library
   * tier in a bind-only state where the lib_word lookup fails. A
   * regression that applies all names in the L1 pass would resolve
   * usr_word here too. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, lib_slot));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, usr_slot));
  {
    fr_slot_id_t resolved = 0;

    TEST_ASSERT_EQUAL(FR_OK,
                      fr_slot_id_for_name(&s_runtime, "lib_word", &resolved));
    TEST_ASSERT_EQUAL(lib_slot, resolved);
    TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                      fr_slot_id_for_name(&s_runtime, "usr_word", &resolved));
  }
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, lib_slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(5, value);

  /* L2 pass: user binding lands and resolves by name; library name still
   * resolves to the same slot. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, lib_slot));
  TEST_ASSERT_FALSE(fr_slot_is_overlay(&s_runtime, usr_slot));
  {
    fr_slot_id_t resolved = 0;

    TEST_ASSERT_EQUAL(FR_OK,
                      fr_slot_id_for_name(&s_runtime, "lib_word", &resolved));
    TEST_ASSERT_EQUAL(lib_slot, resolved);
    TEST_ASSERT_EQUAL(FR_OK,
                      fr_slot_id_for_name(&s_runtime, "usr_word", &resolved));
    TEST_ASSERT_EQUAL(usr_slot, resolved);
  }
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, lib_slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(5, value);
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, usr_slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(7, value);
}

/* A standalone L2 pass — with no preceding L1 pass on the same payload —
 * has no map to translate decoded local ids against. The new entry point
 * surfaces FR_ERR_NOT_FOUND rather than silently applying L2 binds against
 * stale or zero maps. Calling order matters; the boot pipeline owns it. */
static void test_user_restore_without_prior_library_returns_not_found(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));

  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND, fr_persist_restore_user(&s_runtime));
}

/* SPEC D10 + D5 acceptance #9: receiving install-library drops L1 from the
 * device — runtime binds AND the L1 closure inside NVS — before accepting
 * the next definitions. L2 bytes in NVS are preserved byte-for-byte across
 * the entry. The test seeds the committed image with both-tier bytes the way
 * a save would, captures the pre-install-library NVS bytes, re-issues
 * install-library, and asserts:
 *   - runtime lib_word no longer resolves;
 *   - runtime usr_word still resolves;
 *   - the new NVS payload has no BIND for lib_slot;
 *   - the new NVS payload still carries usr_slot's BIND with USER tier,
 *     byte-identical to the pre-payload slice.
 * Against the R51 handler (sets install_tier only) the runtime lib_word
 * assertion fails. Against any impl that re-encodes L2 instead of copying
 * the source bytes the byte-identical slice assertion fails. */
static void test_install_library_drops_l1_runtime_and_nvs_preserves_user(void) {
  uint8_t pre_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t post_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t pre_length = 0;
  uint16_t post_length = 0;
  fr_slot_id_t lib_slot = 0;
  fr_slot_id_t usr_slot = 0;
  fr_slot_id_t scratch_slot = 0;
  char repl_out[FR_REPL_OUTPUT_BYTES];

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_word is 5", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_word is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &lib_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &usr_slot));

  /* Both-tier committed image. The test models the post-save state where the
   * user has issued `save` after an install-library + install-user round.
   * R54's per-line install save has already written intermediate images
   * during the REPL session above; replace them so this seed is the only
   * valid payload. */
  replace_persist_from_runtime(&s_runtime);

  read_committed_payload(NULL, pre_payload, &pre_length);
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_LIBRARY,
                        find_bind_tier_for_slot(pre_payload, pre_length,
                                                lib_slot));
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_USER,
                        find_bind_tier_for_slot(pre_payload, pre_length,
                                                usr_slot));

  /* Slice under test: install-library on receipt drops L1 from runtime and
   * rewrites NVS to L2-only. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "lib_word", &scratch_slot));
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "usr_word", &scratch_slot));
  TEST_ASSERT_EQUAL(usr_slot, scratch_slot);

  read_committed_payload(NULL, post_payload, &post_length);
  TEST_ASSERT_EQUAL_INT(-1,
                        find_bind_tier_for_slot(post_payload, post_length,
                                                lib_slot));
  TEST_ASSERT_EQUAL_INT(FR_TEST_TIER_USER,
                        find_bind_tier_for_slot(post_payload, post_length,
                                                usr_slot));

  /* L2 BIND bytes preserved byte-for-byte. With `lib_word is 5` and
   * `usr_word is 7` the encoder writes magic + version + BIND(lib) +
   * BIND(usr) + (NAME records) + END. Each VALUE_INT BIND is 5 +
   * FR_TEST_TIER_INT_BYTES bytes: tag(1) + slot(2) + tier(1) + value_kind(1)
   * + int(N). The L2 BIND lives at offset 5 + bind_record_length in
   * pre_payload (the first BIND is the L1 lib_word) and at offset 5 in
   * post_payload (L1 was dropped). The 9-byte BIND slice must match. */
  {
    uint16_t bind_record_length =
        (uint16_t)(5u + (uint16_t)FR_TEST_TIER_INT_BYTES);
    uint16_t pre_l2_offset = (uint16_t)(5u + bind_record_length);
    TEST_ASSERT_GREATER_THAN(pre_l2_offset + bind_record_length, pre_length);
    TEST_ASSERT_GREATER_THAN((uint16_t)(5u + bind_record_length), post_length);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(&pre_payload[pre_l2_offset],
                                  &post_payload[5], bind_record_length);
  }
}

/* SPEC D3 + D9 + D10 close on the install-library lifecycle: a fresh
 * install over the wire (`install-library` + the library lines) replaces
 * every prior L1 record on the device, and the replacement persists across
 * a power cycle. Without per-line save during install, the new L1 lives
 * only in the runtime overlay — reset + boot-restore would lose it.
 *
 * Library v1 = {lib_a is 1, lib_b is 2}. Add a user word, save the user
 * tier. Power cycle (base-image reinstall + the two-call boot restore):
 * all three resolve. Issue install-library + `lib_b is 99` — the install
 * receipt drops lib_a (D10) and the line that follows persists lib_b's
 * new value into NVS (D3). Power cycle again: lib_a is gone for good,
 * lib_b reads 99, the user word survives. The pre-R54 handler stops at
 * the runtime overlay, so lib_b would be missing after the second power
 * cycle — the final assertion block catches that. */
static void test_install_library_persists_replacement_l1(void) {
  char repl_out[FR_REPL_OUTPUT_BYTES];
  fr_slot_id_t scratch = 0;
  fr_tagged_t tagged = 0;
  fr_int_t value = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));

  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_a is 1", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_b is 2", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-user", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "usr_x is 7", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));

  /* Boot cycle 1: all three words from library v1 + user state restore. */
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lib_a", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lib_b", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "usr_x", &scratch));

  /* Library v2 = {lib_b is 99}. install-library wipes lib_a from runtime
   * and NVS; the next line writes lib_b=99 through to NVS. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "install-library", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_repl_eval_line(&s_runtime, "lib_b is 99", repl_out,
                                      (uint16_t)sizeof(repl_out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", repl_out);

  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "lib_a", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lib_b", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, scratch, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(99, value);

  /* Boot cycle 2: prove the replacement persisted. Without R54's per-line
   * save during install, lib_b would not resolve here. */
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));

  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "lib_a", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lib_b", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, scratch, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(99, value);
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "usr_x", &scratch));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, scratch, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(tagged, &value));
  TEST_ASSERT_EQUAL(7, value);
}

static void tier_eval_expect(const char *line, const char *expected) {
  char out[FR_REPL_OUTPUT_BYTES];

  TEST_ASSERT_EQUAL_MESSAGE(
      FR_OK, fr_repl_eval_line(&s_runtime, line, out, (uint16_t)sizeof(out)),
      line);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(expected, out, line);
}

/* ADR 0090: with no mounted image (safe boot skips the boot mount), a save
 * has no source for kept records and writes only what the runtime holds.
 * Before, it copied the library records of the newest image: the new word
 * had taken the slot of a library word that the runtime did not know, the
 * image failed its mount, and the save fell back to the older image. */
static void test_save_with_no_mounted_image_keeps_its_own_code(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  fr_platform_persist_unmount();
  tier_eval_expect("f is fn [ 1 ]", "ok\n");
  tier_eval_expect("save", "ok\n");

  tier_boot();
  tier_eval_expect("f:", "1\nok\n");
  {
    fr_slot_id_t slot = 0;

    TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                      fr_slot_id_for_name(&s_runtime, "lw", &slot));
  }
}

static fr_code_object_id_t tier_code_id_of(const char *name) {
  fr_slot_id_t slot = 0;
  fr_tagged_t tagged = 0;
  fr_code_object_id_t code_id = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, name, &slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_code_object_id(tagged, &code_id));
  return code_id;
}

/* ADR 0090: a full encode gives the library closure the lower ids. Before,
 * `f` (saved before install-library) got a lower code id than `lw`, and the
 * next save left out the code of `f`. */
static void test_library_closure_first_keeps_user_code(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("f is fn [ 1 ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  TEST_ASSERT_LESS_THAN(tier_code_id_of("f"), tier_code_id_of("lw"));
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("g is fn [ 2 ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("restore", "ok\n");
  tier_eval_expect("g:", "2\nok\n");
  tier_boot();
  tier_eval_expect("f:", "1\nok\n");
  tier_eval_expect("lw:", "42\nok\n");
  tier_eval_expect("g:", "2\nok\n");
}

#if FR_FEATURE_TEXT
static fr_object_id_t tier_object_id_of(const char *name) {
  fr_slot_id_t slot = 0;
  fr_tagged_t tagged = 0;
  fr_object_id_t object_id = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, name, &slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, slot, &tagged));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_object_id(tagged, &object_id));
  return object_id;
}

/* The same rule for objects: a user Text made before install-library and a
 * library Text made after it. */
static void test_library_closure_first_keeps_user_text(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("ut is \"user\"", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lt is \"lib\"", "ok\n");
  TEST_ASSERT_LESS_THAN(tier_object_id_of("ut"), tier_object_id_of("lt"));
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("g is 2", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("text.equals?: ut, \"user\"", "true\nok\n");
  tier_eval_expect("text.equals?: lt, \"lib\"", "true\nok\n");
  tier_eval_expect("g", "2\nok\n");
}
#endif

static void tier_eval_ok(const char *line) {
  char out[FR_REPL_OUTPUT_BYTES];

  TEST_ASSERT_EQUAL_MESSAGE(
      FR_OK, fr_repl_eval_line(&s_runtime, line, out, (uint16_t)sizeof(out)),
      line);
}

/* ADR 0091: a user redefinition of a library word survives save. Before,
 * the save that keeps the library records wrote a second NAME for the slot,
 * and the mount refused the image. */
static void test_user_redefinition_of_library_word_survives_save(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 1 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lw is fn [ 2 ]");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("lw:", "2\nok\n");
  tier_eval_expect("clear", "ok\n");
  tier_eval_expect("lw:", "2\nok\n");
  tier_eval_expect("restore", "ok\n");
  tier_eval_expect("lw:", "2\nok\n");
  tier_boot();
  tier_eval_expect("lw:", "2\nok\n");
  /* A second save reads the library copy that the mount kept. */
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("lw:", "2\nok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("lw:", "1\nok\n");
  tier_boot();
  tier_eval_expect("lw:", "1\nok\n");
}

/* ADR 0091: install-library drops the library copy that a user value hides,
 * and a library definition of that name replaces the user value. */
static void test_library_definition_replaces_a_user_redefinition(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 1 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lw is fn [ 2 ]");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_ok("lw is fn [ 3 ]");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("lw:", "3\nok\n");
  tier_boot();
  tier_eval_expect("lw:", "3\nok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("lw:", "3\nok\n");
}

#if FR_FEATURE_TEXT
static void test_user_redefinition_of_library_text_survives_save(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lt is \"lib\"", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lt is \"usr\"");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("text.equals?: lt, \"usr\"", "true\nok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("text.equals?: lt, \"lib\"", "true\nok\n");
}
#endif

/* The bytes of a CODE, BIND or NAME record at `i`, or 0. */
static uint16_t tier_record_length(const uint8_t *p, uint16_t i) {
  switch (p[i]) {
  case FR_TEST_TIER_RECORD_CODE: {
    /* Payload 6: the name tail follows the instructions. */
    uint16_t code_length = (uint16_t)p[i + 3] | ((uint16_t)p[i + 4] << 8);
    uint16_t tail_at = (uint16_t)(i + 5u + code_length);

    return (uint16_t)(5u + code_length + 2u +
                      ((uint16_t)p[tail_at] | ((uint16_t)p[tail_at + 1] << 8)));
  }
  case FR_TEST_TIER_RECORD_NAME:
    return (uint16_t)(4u + p[i + 3]);
  case FR_TEST_TIER_RECORD_BIND:
    switch (p[i + 4]) {
    case FR_TEST_TIER_VALUE_INT:
      return (uint16_t)(5u + FR_TEST_TIER_INT_BYTES);
    case FR_TEST_TIER_VALUE_CODE:
    case FR_TEST_TIER_VALUE_NATIVE:
    case FR_TEST_TIER_VALUE_OBJECT:
      return 7u;
    default:
      return 5u;
    }
  default:
    return 0;
  }
}

/* ADR 0091: the format does not fix the BIND order. When the user BIND of a
 * slot comes before its library BIND, the library pass of the boot still
 * mounts the name. */
static void
test_name_of_a_slot_with_two_binds_mounts_in_the_library_pass(void) {
  uint8_t header[FR_PERSIST_HEADER_BYTES];
  uint8_t payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t moved[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t image[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t length = 0;
  uint16_t library_at = 0;
  uint16_t user_at = 0;
  uint16_t user_length = 0;
  uint16_t used = 0;
  fr_slot_id_t slot_id = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 1 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lw is fn [ 2 ]");
  tier_eval_expect("save", "ok\n");
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lw", &slot_id));
  read_committed_payload(header, payload, &length);

  for (uint16_t i = 5; i < length && payload[i] != FR_TEST_TIER_RECORD_END;
       i = (uint16_t)(i + tier_record_length(payload, i))) {
    TEST_ASSERT_NOT_EQUAL(0, tier_record_length(payload, i));
    if (payload[i] == FR_TEST_TIER_RECORD_BIND &&
        ((uint16_t)payload[i + 1] | ((uint16_t)payload[i + 2] << 8)) ==
            slot_id) {
      if (payload[i + 3] == FR_TEST_TIER_LIBRARY) {
        library_at = i;
      } else {
        user_at = i;
        user_length = tier_record_length(payload, i);
      }
    }
  }
  TEST_ASSERT_TRUE(library_at != 0 && user_at > library_at);
  /* Move the user BIND in front of the library BIND. */
  memcpy(moved, payload, library_at);
  used = library_at;
  memcpy(&moved[used], &payload[user_at], user_length);
  used = (uint16_t)(used + user_length);
  memcpy(&moved[used], &payload[library_at], (size_t)(user_at - library_at));
  used = (uint16_t)(used + (user_at - library_at));
  memcpy(&moved[used], &payload[user_at + user_length],
         (size_t)(length - user_at - user_length));
  used = (uint16_t)(used + (length - user_at - user_length));
  TEST_ASSERT_EQUAL_UINT16(length, used);
  memcpy(&image[FR_PERSIST_HEADER_BYTES], moved, used);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               image, used, fr_crc32(moved, used)));
  TEST_ASSERT_EQUAL(FR_OK,
                    test_persist_commit_image(
                        image, (uint16_t)(FR_PERSIST_HEADER_BYTES + used)));

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lw", &slot_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_restore_user(&s_runtime));
  tier_eval_expect("lw:", "2\nok\n");
}

/* ADR 0091: the decoder holds FR_PROFILE_MAX_SLOTS BIND records, and a slot
 * with a user redefinition of a library word has two. The save checks the
 * count before its commit. */
static void test_save_checks_the_bind_limit_before_its_commit(void) {
  uint8_t before[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t after[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t before_length = 0;
  uint16_t after_length = 0;
  fr_diagnostic_t diag = {0};
  fr_slot_id_t library_slot = 0;
  fr_slot_id_t spare_slot = FR_PROFILE_MAX_SLOTS;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 1 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lw is fn [ 2 ]");
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_slot_id_for_name(&s_runtime, "lw", &library_slot));
  /* Every other slot but one gets a value: the slot of `lw` has two BINDs,
   * so the image has exactly FR_PROFILE_MAX_SLOTS of them. */
  for (fr_slot_id_t slot = 0; slot < FR_PROFILE_MAX_SLOTS; slot++) {
    if (slot == library_slot) {
      continue;
    }
    if (spare_slot == FR_PROFILE_MAX_SLOTS) {
      spare_slot = slot;
      continue;
    }
    TEST_ASSERT_EQUAL(
        FR_OK, fr_slot_write(&s_runtime, slot, FR_TAGGED_INT_LITERAL(5)));
    fr_persist_session_install_tier_stamp_slot(&s_runtime, slot);
  }
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  read_committed_payload(NULL, before, &before_length);

  /* One BIND more fails before the commit with its note; the mounted image
   * stays. */
  TEST_ASSERT_EQUAL(
      FR_OK, fr_slot_write(&s_runtime, spare_slot, FR_TAGGED_INT_LITERAL(5)));
  fr_persist_session_install_tier_stamp_slot(&s_runtime, spare_slot);
  s_runtime.diag = &diag;
  TEST_ASSERT_EQUAL(FR_ERR_CAPACITY, fr_persist_save(&s_runtime));
  s_runtime.diag = NULL;
  TEST_ASSERT_EQUAL(FR_DIAG_LIMIT, diag.kind);
  TEST_ASSERT_EQUAL_STRING("saved value table", diag.context_name);
  TEST_ASSERT_EQUAL(FR_PROFILE_MAX_SLOTS, diag.expected);
  TEST_ASSERT_EQUAL_UINT8(FR_DIAG_UNIT_COUNT, diag.unit);
  read_committed_payload(NULL, after, &after_length);
  TEST_ASSERT_EQUAL_UINT16(before_length, after_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(before, after, before_length);
}

/* After the wipe of `install-library`, each user value stays and the
 * library value changed with `set` is gone. */
static void tier_expect_kept_user_values(void) {
  fr_slot_id_t slot_id = 0;

  tier_eval_expect("lw:", "2\nok\n");
  tier_eval_expect("lv", "3\nok\n");
  tier_eval_expect("lf:", "5\nok\n");
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "lc", &slot_id));
}

/* ADR 0091 addendum: the wipe of `install-library` keeps a user value that
 * is not saved yet, and only the library value under it goes. Before, the
 * user redefinition went with its name. `set` keeps the stamp of a slot, so
 * a `set` on a library value goes with the library. The kept value can hold
 * library code. A later library definition replaces the user value. */
static void test_install_library_keeps_an_unsaved_user_redefinition(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 1 ]", "ok\n");
  tier_eval_expect("lv is 4", "ok\n");
  tier_eval_expect("lc is 4", "ok\n");
  tier_eval_expect("lf is fn [ 1 ]", "ok\n");
  tier_eval_expect("lw2 is fn [ 5 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_ok("lw is fn [ 2 ]");
  tier_eval_ok("lv is 2");
  tier_eval_expect("set lv to 3", "ok\n");
  tier_eval_ok("lf is lw2");
  tier_eval_expect("set lc to 5", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_expect_kept_user_values();
  tier_eval_expect("clear", "ok\n");
  tier_expect_kept_user_values();
  tier_eval_expect("restore", "ok\n");
  tier_expect_kept_user_values();
  tier_boot();
  tier_expect_kept_user_values();
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_expect_kept_user_values();

  /* A library definition replaces the user value (ADR 0091 decision 4). */
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 3 ]", "ok\n");
  tier_eval_expect("lw:", "3\nok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("lw:", "3\nok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("lw:", "3\nok\n");
}

/* An overlay with no tier stamp is a user value too, as the encoder counts
 * it; the C API can write one. */
static void test_install_library_keeps_an_unstamped_overlay(void) {
  fr_slot_id_t slot_id = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lv is 4", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lv", &slot_id));
  fr_persist_session_reset();
  TEST_ASSERT_EQUAL(
      FR_OK, fr_slot_write(&s_runtime, slot_id, FR_TAGGED_INT_LITERAL(7)));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lv", "7\nok\n");
  tier_boot();
  tier_eval_expect("lv", "7\nok\n");
}

#if FR_FEATURE_COMPILER && FR_PROFILE_MAX_OVERLAY_NAMES > 0
/* ADR 0084: a saved word keeps its parameter names. */

/* The saved image of `f is fn with a, b [ 0 ]`, with the name tail of its
 * CODE record (the first record) and the arity of its instruction header
 * replaced, given to the restore of a fresh runtime. The mount points into
 * the payload, as into flash, so the payload lives on after the call. */
static fr_err_t tier_restore_with_name_tail(const uint8_t *tail,
                                            uint16_t tail_length,
                                            uint8_t arity) {
  static uint8_t spliced[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint16_t length = 0;
  uint16_t code_length = 0;
  uint16_t tail_at = 0;
  uint16_t rest_at = 0;
  uint16_t used = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("f is fn with a, b [ 0 ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  read_committed_payload(NULL, payload, &length);
  TEST_ASSERT_EQUAL_UINT8(FR_TEST_TIER_RECORD_CODE, payload[5]);
  code_length = (uint16_t)payload[8] | ((uint16_t)payload[9] << 8);
  tail_at = (uint16_t)(10u + code_length);
  rest_at = (uint16_t)(tail_at + 2u +
                       ((uint16_t)payload[tail_at] |
                        ((uint16_t)payload[tail_at + 1] << 8)));
  memcpy(spliced, payload, tail_at);
  spliced[12] = arity; /* CODE at 5: tag, id, length, then the header */
  used = tail_at;
  write_u16_le(&spliced[used], tail_length);
  used = (uint16_t)(used + 2u);
  if (tail_length > 0) {
    memcpy(&spliced[used], tail, tail_length);
  }
  used = (uint16_t)(used + tail_length);
  memcpy(&spliced[used], &payload[rest_at], (size_t)(length - rest_at));
  used = (uint16_t)(used + (length - rest_at));
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("keep is 7", "ok\n");
  return fr_persist_payload_restore(&s_runtime, spliced, used);
}

/* A refused restore changes nothing: the runtime still holds only `keep`. */
static void tier_expect_only_keep(void) {
  fr_slot_id_t slot_id = 0;

  TEST_ASSERT_EQUAL_UINT16(1, fr_slot_project_name_count(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "f", &slot_id));
  tier_eval_expect("keep", "7\nok\n");
}

/* Each bad name tail is refused, and the runtime does not change. The count
 * rule also refuses names on a word with no parameters. */
static void test_saved_name_tails_are_checked(void) {
  static const struct {
    const char *tail;
    uint16_t length;
    uint8_t arity;
    fr_err_t expected;
  } cases[] = {
      {"a\0b", 4, 2, FR_OK},           /* two names */
      {"", 0, 2, FR_OK},               /* no names */
      {"\0b", 3, 2, FR_ERR_CORRUPT},   /* an empty name */
      {"a+b\0c", 6, 2, FR_ERR_CORRUPT}, /* not one name token */
      {"if\0b", 5, 2, FR_ERR_CORRUPT}, /* a reserved name */
      {"a\0a", 4, 2, FR_ERR_CORRUPT},  /* one name twice */
      {"a\0b", 3, 2, FR_ERR_CORRUPT},  /* no final NUL */
      {"a", 2, 2, FR_ERR_CORRUPT},     /* one name for two parameters */
      {"", 0, 0, FR_OK},               /* no parameters, no names */
      {"a", 2, 0, FR_ERR_CORRUPT},     /* a name with no parameters */
  };
  static uint8_t long_name[FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 4];
  static uint8_t long_tail[FR_MAX_DEFINITION_PARAM_NAME_BYTES + 1];
  fr_slot_id_t slot_id = 0;

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    TEST_ASSERT_EQUAL(cases[i].expected,
                      tier_restore_with_name_tail(
                          (const uint8_t *)cases[i].tail, cases[i].length,
                          cases[i].arity));
    if (cases[i].expected == FR_OK) {
      TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "f", &slot_id));
    } else {
      tier_expect_only_keep();
    }
  }
  /* With no names, `see` shows `arg0` and so on. */
  TEST_ASSERT_EQUAL(FR_OK, tier_restore_with_name_tail(NULL, 0, 2));
  tier_eval_expect("see f", "overlay code\nto f with arg0, arg1 [ 0 ]\nok\n");

  /* A name one byte above the token limit, then a second name. */
  memset(long_name, 'x', FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 1);
  long_name[FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 1] = '\0';
  long_name[FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 2] = 'b';
  long_name[FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 3] = '\0';
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT, tier_restore_with_name_tail(
                                       long_name, sizeof(long_name), 2));
  tier_expect_only_keep();
  /* A tail one byte above the bound of a definition. */
  memset(long_tail, 'a', sizeof(long_tail));
  long_tail[sizeof(long_tail) - 1u] = '\0';
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT, tier_restore_with_name_tail(
                                       long_tail, sizeof(long_tail), 2));
  tier_expect_only_keep();
  /* Names on code with more parameters than a definition can have: one
   * valid name for each parameter, and still refused. */
  {
    static uint8_t names[(FR_PROFILE_PARSE_MAX_PARAMS + 1) * 3];
    uint16_t length = 0;

    for (int i = 0; i <= FR_PROFILE_PARSE_MAX_PARAMS; i++) {
      names[length++] = 'p';
      names[length++] = (uint8_t)('a' + i);
      names[length++] = '\0';
    }
    TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                      tier_restore_with_name_tail(
                          names, length,
                          (uint8_t)(FR_PROFILE_PARSE_MAX_PARAMS + 1)));
  }
  tier_expect_only_keep();
}

/* Every parameter name at the token limit survives a save and a boot. */
static void test_longest_parameter_names_survive_save(void) {
  static fr_compile_overlay_update_t update;
  static char line[FR_MAX_DEFINITION_PARAM_NAME_BYTES + 64];
  const char *names = NULL;
  uint16_t names_len = 0;
  fr_slot_id_t slot_id = 0;
  fr_tagged_t value = 0;
  fr_code_object_id_t code_id = 0;
  int used = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  used = snprintf(line, sizeof(line), "to long with ");
  for (int i = 0; i < FR_PROFILE_PARSE_MAX_PARAMS; i++) {
    if (i > 0) {
      used += snprintf(line + used, sizeof(line) - (size_t)used, ", ");
    }
    memset(line + used, 'a' + i, FR_PROFILE_PARSE_MAX_TOKEN_BYTES);
    used += FR_PROFILE_PARSE_MAX_TOKEN_BYTES;
  }
  snprintf(line + used, sizeof(line) - (size_t)used, " [ 0 ]");
  TEST_ASSERT_EQUAL(FR_OK, fr_compile_overlay_update_for_runtime(
                               &s_runtime, line, &update));
  TEST_ASSERT_EQUAL(FR_OK, fr_overlay_apply(&s_runtime, &update.overlay_update));
  tier_eval_expect("save", "ok\n");
  tier_boot();
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "long", &slot_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, slot_id, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_code_object_id(value, &code_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_code_get_param_names(&s_runtime, code_id,
                                                   &names, &names_len));
  TEST_ASSERT_EQUAL_UINT16(FR_MAX_DEFINITION_PARAM_NAME_BYTES, names_len);
  for (int i = 0; i < FR_PROFILE_PARSE_MAX_PARAMS; i++) {
    const char *name = &names[i * (FR_PROFILE_PARSE_MAX_TOKEN_BYTES + 1)];

    TEST_ASSERT_EQUAL_size_t(FR_PROFILE_PARSE_MAX_TOKEN_BYTES, strlen(name));
    TEST_ASSERT_EQUAL_CHAR('a' + i, name[0]);
  }
}

/* A library word and a user word with the same body and other parameter
 * names keep their own names: the save writes one CODE record for two code
 * entries only when their names are equal too. */
static void test_equal_bodies_keep_their_own_names(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lib_inc is fn with lib_arg [ lib_arg + 1 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("user_inc is fn with user_arg [ user_arg + 1 ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("see lib_inc",
                   "overlay code\nto lib_inc with lib_arg [ lib_arg + 1 ]\n"
                   "ok\n");
  tier_eval_expect("see user_inc",
                   "overlay code\nto user_inc with user_arg [ user_arg + 1 ]\n"
                   "ok\n");
}

/* `see` never shows a local with the name of a parameter, and its source
 * parses back. */
static void test_see_keeps_a_local_apart_from_the_parameters(void) {
  char line[256];
  char expected[sizeof(line) + 32];
  char out[FR_REPL_OUTPUT_BYTES];
  int used = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  used = snprintf(line, sizeof(line), "to f with ");
  for (int i = 0; i < FR_PROFILE_PARSE_MAX_PARAMS; i++) {
    used += snprintf(line + used, sizeof(line) - (size_t)used, "%slocal0%.*s",
                     i > 0 ? ", " : "", i, "________");
  }
  snprintf(line + used, sizeof(line) - (size_t)used, " [ x is 5 ; x ]");
  tier_eval_expect(line, "ok\n");
  snprintf(expected, sizeof(expected), "%s",
           "overlay code\n");
  used = snprintf(line, sizeof(line), "to f with ");
  for (int i = 0; i < FR_PROFILE_PARSE_MAX_PARAMS; i++) {
    used += snprintf(line + used, sizeof(line) - (size_t)used, "%slocal0%.*s",
                     i > 0 ? ", " : "", i, "________");
  }
  snprintf(line + used, sizeof(line) - (size_t)used,
           " [ local0%.*s is 5 ; local0%.*s ]", FR_PROFILE_PARSE_MAX_PARAMS,
           "________", FR_PROFILE_PARSE_MAX_PARAMS, "________");
  snprintf(expected, sizeof(expected), "overlay code\n%s\nok\n", line);
  TEST_ASSERT_EQUAL(FR_OK, fr_repl_eval_line(&s_runtime, "see f", out,
                                             (uint16_t)sizeof(out)));
  TEST_ASSERT_EQUAL_STRING(expected, out);
  /* The shown source defines the same word again. */
  tier_eval_expect(line, "ok\n");
  used = snprintf(line, sizeof(line), "f: 1");
  for (int i = 1; i < FR_PROFILE_PARSE_MAX_PARAMS; i++) {
    used += snprintf(line + used, sizeof(line) - (size_t)used, ", %d", i + 1);
  }
  tier_eval_expect(line, "5\nok\n");
}

/* `see` does not render a name run that a C caller installed with no final
 * NUL or with another count, so it reads no byte past the run. It shows the
 * instructions. */
static void test_see_refuses_a_bad_name_run(void) {
  static const char empty_names[256] = {0};
  static const struct {
    uint8_t arity;
    const char *names;
    uint16_t length;
  } cases[] = {
      {0, "local0", 6},                         /* no final NUL */
      {1, "a\0b", 3},                           /* the count fits, no final NUL */
      {0, "a", 2},                              /* a name with no parameters */
      {0, empty_names, sizeof(empty_names)},    /* 256 names, no parameters */
  };
  char out[FR_REPL_OUTPUT_BYTES];

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    uint8_t code[] = {FR_INSTRUCTION_FORMAT_VERSION, 3, cases[i].arity,
                      FR_OP_PUSH_NIL, FR_OP_RETURN};
    const fr_image_code_object_t objects[] = {
        {.instructions = {.bytes = code, .length = sizeof(code)},
         .param_names = cases[i].names,
         .param_names_length = cases[i].length},
    };
    const fr_image_slot_init_t slots[] = {
        {FR_SLOT_BOOT, {FR_IMAGE_REF_CODE_OBJECT, 0, 0}},
    };
    const fr_overlay_update_t update = {
        .slot_inits = slots,
        .slot_init_count = 1,
        .code_objects = objects,
        .code_object_count = 1,
    };

    TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
    if ((uint32_t)s_runtime.code.ram_code_used + sizeof(code) +
            cases[i].length >
        sizeof(s_runtime.code.ram_code_bytes)) {
      continue; /* the pending code area of a small profile has no room */
    }
    TEST_ASSERT_EQUAL(FR_OK, fr_overlay_apply(&s_runtime, &update));
    TEST_ASSERT_EQUAL(FR_OK, fr_repl_eval_line(&s_runtime, "see boot", out,
                                               (uint16_t)sizeof(out)));
    TEST_ASSERT_NOT_NULL(strstr(out, ";; source reconstruction unavailable"));
  }
}

#if FR_FEATURE_RECORDS
/* Two equal TEXT records, or two shapes with the same name and fields,
 * would get one id at the mount: phase C refuses them before any change. */
static void test_repeated_text_and_shape_records_are_refused(void) {
  static const uint8_t texts[] = {
      'F', 'R', 'P', 'O', FR_TEST_TIER_PAYLOAD_VERSION,
      5, 0, 0, 2, 0, 'h', 'i', /* TEXT 0 "hi" */
      5, 1, 0, 2, 0, 'h', 'i', /* TEXT 1 "hi" */
      FR_TEST_TIER_RECORD_END};
  static const uint8_t shapes[] = {
      'F', 'R', 'P', 'O', FR_TEST_TIER_PAYLOAD_VERSION,
      6, 0, 0, 1, 0, 'P', 1, 0, 1, 0, 'x', /* SHAPE 0 P { x } */
      6, 1, 0, 1, 0, 'P', 1, 0, 1, 0, 'x', /* SHAPE 1 P { x } */
      FR_TEST_TIER_RECORD_END};

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, texts,
                                               (uint16_t)sizeof(texts)));
  TEST_ASSERT_EQUAL_UINT16(0, s_runtime.objects.count);
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_payload_restore(&s_runtime, shapes,
                                               (uint16_t)sizeof(shapes)));
  TEST_ASSERT_EQUAL_UINT16(0, s_runtime.objects.count);
}
#endif

/* No profile has base objects, so a CELLS or RECORD value names only
 * objects of its own image (ADR 0084, ADR 0035). */
static void test_base_image_has_no_objects(void) {
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL_UINT16(0, s_runtime.objects.base_count);
}

/* Code with more parameters than a definition can have comes only from
 * `apply`, with no names: it saves and mounts, as before. */
static void test_unnamed_code_above_the_parameter_limit_saves(void) {
  uint8_t code[] = {FR_INSTRUCTION_FORMAT_VERSION, 3,
                    (uint8_t)(FR_PROFILE_PARSE_MAX_PARAMS + 1), FR_OP_PUSH_NIL,
                    FR_OP_RETURN};
  const fr_image_code_object_t objects[] = {
      {.instructions = {.bytes = code, .length = sizeof(code)}},
  };
  const fr_image_slot_init_t slots[] = {
      {FR_SLOT_BOOT, {FR_IMAGE_REF_CODE_OBJECT, 0, 0}},
  };
  const fr_overlay_update_t update = {
      .slot_inits = slots,
      .slot_init_count = 1,
      .code_objects = objects,
      .code_object_count = 1,
  };
  static fr_overlay_update_decoded_t decoded;
  uint8_t bytes[128];
  uint16_t length = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_overlay_update_encode(&update, bytes,
                                                    (uint16_t)sizeof(bytes),
                                                    &length));
  TEST_ASSERT_EQUAL(FR_OK, fr_overlay_update_decode(bytes, length, &decoded));
  TEST_ASSERT_EQUAL(FR_OK, fr_overlay_apply(&s_runtime, &decoded.update));
  tier_eval_expect("save", "ok\n");
  tier_boot();
}

/* Only a C caller can install a bad name tail. The save refuses it before
 * its commit, so no image holds names that the mount refuses. */
static void test_save_refuses_a_bad_name_tail(void) {
  uint8_t code[] = {FR_INSTRUCTION_FORMAT_VERSION, 3, 1, FR_OP_PUSH_NIL,
                    FR_OP_RETURN};
  const fr_image_code_object_t objects[] = {
      {.instructions = {.bytes = code, .length = sizeof(code)},
       .param_names = "if",
       .param_names_length = 3},
  };
  const fr_image_slot_init_t slots[] = {
      {FR_SLOT_BOOT, {FR_IMAGE_REF_CODE_OBJECT, 0, 0}},
  };
  const fr_overlay_update_t update = {
      .slot_inits = slots,
      .slot_init_count = 1,
      .code_objects = objects,
      .code_object_count = 1,
  };
  static uint8_t before[FR_PROFILE_PERSISTENCE_BYTES];
  static uint8_t after[FR_PROFILE_PERSISTENCE_BYTES];
  char out[FR_REPL_OUTPUT_BYTES];
  uint16_t before_length = 0;
  uint16_t after_length = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("save", "ok\n");
  read_committed_payload(NULL, before, &before_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_overlay_apply(&s_runtime, &update));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT, fr_repl_eval_line(&s_runtime, "save", out,
                                                      (uint16_t)sizeof(out)));
  read_committed_payload(NULL, after, &after_length);
  TEST_ASSERT_EQUAL_UINT16(before_length, after_length);
  TEST_ASSERT_EQUAL_MEMORY(before, after, before_length);
}
#endif

#if FR_PROFILE_MAX_OVERLAY_NAMES > 0
/* ADR 0089: a name keeps its slot across tier wipes. */
static fr_err_t tier_eval_err(const char *line) {
  char out[FR_REPL_OUTPUT_BYTES];

  return fr_repl_eval_line(&s_runtime, line, out, (uint16_t)sizeof(out));
}

static uint16_t tier_reserved_count(void) {
  uint16_t count = 0;

  for (uint16_t i = 0; i < fr_slot_project_name_count(&s_runtime); i++) {
    fr_slot_id_t slot_id = 0;
    const char *name = NULL;
    uint8_t length = 0;

    if (fr_slot_reserved_name_at(&s_runtime, i, &slot_id, &name, &length) ==
        FR_OK) {
      count++;
    }
  }
  return count;
}

/* The slot of the one reserved entry. */
static fr_slot_id_t tier_reserved_slot(void) {
  fr_slot_id_t slot_id = 0;

  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  for (uint16_t i = 0; i < fr_slot_project_name_count(&s_runtime); i++) {
    fr_slot_id_t found = 0;
    const char *name = NULL;
    uint8_t length = 0;

    if (fr_slot_reserved_name_at(&s_runtime, i, &found, &name, &length) ==
        FR_OK) {
      slot_id = found;
    }
  }
  return slot_id;
}

/* Library word `lw` (42), user word `f` that calls it, then the library comes
 * again: `lw` is reserved, because `f` calls its slot. */
static void tier_reinstall_with_called_word(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("f is fn [ lw: ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
}

static void test_reinstall_keeps_the_slot_of_a_called_word(void) {
  tier_reinstall_with_called_word();
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_eval_expect("lw is fn [ 43 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("f:", "43\nok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("restore", "ok\n");
  tier_eval_expect("f:", "43\nok\n");
  tier_boot();
  tier_eval_expect("f:", "43\nok\n");
}

static void test_removed_word_never_takes_another_name(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("f is fn [ 0 ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("f is fn [ lw: ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("r is fn [ 99 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  TEST_ASSERT_EQUAL(FR_ERR_TYPE, tier_eval_err("f:"));
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  TEST_ASSERT_EQUAL(FR_ERR_TYPE, tier_eval_err("f:"));
  tier_eval_expect("r:", "99\nok\n");
}

static void test_wipe_sequences_keep_a_called_word(void) {
  /* (c): a definition in library mode after wipe-user. */
  tier_reinstall_with_called_word();
  tier_eval_expect("lw is fn [ 43 ]", "ok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("f is fn [ lw: ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("restore", "ok\n");
  tier_eval_expect("f:", "43\nok\n");
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
  tier_boot();
  tier_eval_expect("f:", "43\nok\n");
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
  /* (d): install-user, then wipe-user, then the user word again. */
  tier_reinstall_with_called_word();
  tier_eval_expect("lw is fn [ 43 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("wipe-user", "ok\n");
  tier_eval_expect("f is fn [ lw: ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_eval_expect("restore", "ok\n");
  tier_eval_expect("f:", "43\nok\n");
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
  tier_boot();
  tier_eval_expect("f:", "43\nok\n");
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
}

static void test_reservation_lives_while_code_calls_it(void) {
  fr_slot_id_t reserved_slot = 0;
  fr_slot_id_t slot_id = 0;

  tier_reinstall_with_called_word();
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("save", "ok\n");
  reserved_slot = tier_reserved_slot();
  tier_eval_expect("clear", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_eval_expect("restore", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_boot();
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_eval_expect("see f", "overlay code\nto f [ lw: ]\nok\n");
  /* The last call goes: the next save drops the reservation, and its slot
   * is free for a new name. */
  tier_eval_expect("f is fn [ 1 ]", "ok\n");
  tier_eval_expect("save", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(0, tier_reserved_count());
  tier_eval_expect("n is 5", "ok\n");
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "n", &slot_id));
  TEST_ASSERT_EQUAL_UINT16(reserved_slot, slot_id);
}

static void test_rollbacks_keep_a_reservation(void) {
  fr_slot_id_t slot_id = 0;
  fr_tagged_t value = FR_TAGGED_INT_LITERAL(1);
  uint16_t names = 0;
  uint16_t count = 0;

  tier_reinstall_with_called_word();
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("boom is fn [ 1 / 0 ]", "ok\n");
  names = fr_slot_project_name_count(&s_runtime);
  count = fr_slot_count(&s_runtime);
  /* A body that calls a reserved name fails as an unknown name. */
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND, tier_eval_err("g is fn [ lw: ]"));
  /* A definition of the reserved name that fails to compile. */
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND, tier_eval_err("lw is fn [ nope: ]"));
  /* A value binding whose code fails, for the reserved and a new name. */
  TEST_ASSERT_EQUAL(FR_ERR_DOMAIN, tier_eval_err("lw is boom:"));
  TEST_ASSERT_EQUAL(FR_ERR_DOMAIN, tier_eval_err("x is boom:"));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, tier_reserved_slot(), &value));
  TEST_ASSERT_TRUE(fr_tagged_is_nil(value));
  TEST_ASSERT_EQUAL_UINT16(names, fr_slot_project_name_count(&s_runtime));
  TEST_ASSERT_EQUAL_UINT16(count, fr_slot_count(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "x", &slot_id));
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "lw", &slot_id));
}

static void test_clear_keeps_reserved_slots_from_new_names(void) {
  fr_slot_id_t new_slot = 0;
  fr_slot_id_t reserved_slot = 0;

  tier_reinstall_with_called_word();
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("clear", "ok\n");
  reserved_slot = tier_reserved_slot();
  tier_eval_expect("n is 5", "ok\n");
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "n", &new_slot));
  TEST_ASSERT_NOT_EQUAL(reserved_slot, new_slot);
  TEST_ASSERT_LESS_THAN(fr_slot_count(&s_runtime), reserved_slot);
}

/* A mount refuses a name whose slot has a reserved entry with another name,
 * and the entry stays reserved. */
static void test_mount_refuses_a_name_on_a_reserved_slot(void) {
  fr_slot_id_t slot_id = 0;

  tier_reinstall_with_called_word();
  slot_id = tier_reserved_slot();
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT, fr_slot_mount_project_name(
                                        &s_runtime, "other", 5, slot_id));
  TEST_ASSERT_EQUAL_UINT16(slot_id, tier_reserved_slot());
  TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                    fr_slot_id_for_name(&s_runtime, "other", &slot_id));
}

static void test_an_event_body_keeps_a_reservation(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("to start [ every 1000 [ lw: ] ]", "ok\n");
  tier_eval_expect("start:", "ok\n");
  /* Only the event table holds the body that calls `lw` now. */
  tier_eval_expect("to start [ 1 ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_boot();
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
}

/* Library code that calls a removed user word keeps the reservation through
 * the copied library records, and the buffered and the streaming fast save
 * write the same image. The library word has a named parameter, so its CODE
 * record has a name tail after the stream. */
static void test_library_code_keeps_a_user_reservation(void) {
  uint8_t old_header[FR_PERSIST_HEADER_BYTES];
  uint8_t old_payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t prefix[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t expected_image[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t saved_image[FR_PROFILE_PERSISTENCE_BYTES];
  fr_persist_format_info_t old_info = {0};
  uint16_t old_length = 0;
  uint16_t prefix_length = 0;
  uint16_t expected_payload_length = 0;
  uint16_t saved_payload_length = 0;

  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("ub is fn [ 5 ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("la is fn with n [ ub: ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("wipe-user", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_boot();
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  TEST_ASSERT_EQUAL(FR_ERR_TYPE, tier_eval_err("la: 1"));

  read_committed_payload(old_header, old_payload, &old_length);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_read_header(old_header, &old_info));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_extract_library_records(
                               old_payload, old_length, prefix,
                               (uint16_t)sizeof(prefix), &prefix_length));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_save_encode(
                               &s_runtime, prefix, prefix_length,
                               &expected_image[FR_PERSIST_HEADER_BYTES],
                               (uint16_t)(sizeof(expected_image) -
                                          FR_PERSIST_HEADER_BYTES),
                               &expected_payload_length));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_save(&s_runtime));
  read_committed_payload(saved_image, &saved_image[FR_PERSIST_HEADER_BYTES],
                         &saved_payload_length);
  TEST_ASSERT_EQUAL_UINT16(expected_payload_length, saved_payload_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(&expected_image[FR_PERSIST_HEADER_BYTES],
                                &saved_image[FR_PERSIST_HEADER_BYTES],
                                saved_payload_length);
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
}

/* Decision 8: each malformed image is refused before any runtime change.
 * The runtime holds the valid image and the unsaved word `keep`. */
static void tier_expect_refused(const uint8_t *payload, uint16_t length,
                                fr_err_t expected) {
  uint16_t names = fr_slot_project_name_count(&s_runtime);
  fr_slot_id_t count = fr_slot_count(&s_runtime);
  fr_slot_id_t lw_slot = tier_reserved_slot();
  fr_slot_id_t f_slot = 0;
  fr_slot_id_t slot_id = 0;
  fr_tagged_t f_value = 0;
  fr_tagged_t value = FR_TAGGED_INT_LITERAL(1);

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "f", &f_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, f_slot, &f_value));
  TEST_ASSERT_EQUAL(expected,
                    fr_persist_payload_restore(&s_runtime, payload, length));
  TEST_ASSERT_EQUAL_UINT16(names, fr_slot_project_name_count(&s_runtime));
  TEST_ASSERT_EQUAL_UINT16(count, fr_slot_count(&s_runtime));
  TEST_ASSERT_EQUAL_UINT16(lw_slot, tier_reserved_slot());
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, lw_slot, &value));
  TEST_ASSERT_TRUE(fr_tagged_is_nil(value));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "f", &slot_id));
  TEST_ASSERT_EQUAL_UINT16(f_slot, slot_id);
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, f_slot, &value));
  TEST_ASSERT_EQUAL(f_value, value);
  tier_eval_expect("keep", "7\nok\n");
}

/* The image with one more RESERVED_NAME record before its END. */
static uint16_t tier_add_reservation(const uint8_t *payload, uint16_t length,
                                     uint8_t *out, fr_slot_id_t slot_id,
                                     const char *name, uint8_t name_length) {
  uint16_t used = (uint16_t)(length - 1u);

  memcpy(out, payload, used);
  out[used] = FR_TEST_TIER_RECORD_RESERVED_NAME;
  write_u16_le(&out[used + 1u], slot_id);
  out[used + 3u] = name_length;
  memcpy(&out[used + 4u], name, name_length);
  used = (uint16_t)(used + 4u + name_length);
  out[used] = FR_TEST_TIER_RECORD_END;
  return (uint16_t)(used + 1u);
}

static void test_malformed_reservation_images_are_refused(void) {
  uint8_t payload[FR_PROFILE_PERSISTENCE_BYTES];
  uint8_t bad[FR_PROFILE_PERSISTENCE_BYTES];
  char long_name[FR_PROFILE_MAX_NAME_BYTES + 1];
  uint16_t length = 0;
  uint16_t at = 0;
  uint16_t used = 0;
  fr_slot_id_t f_slot = 0;
  fr_slot_id_t lw_slot = 0;
  fr_slot_id_t free_slot = 0;

  tier_reinstall_with_called_word();
  tier_eval_expect("install-user", "ok\n");
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "f", &f_slot));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(
                               &s_runtime, payload, (uint16_t)sizeof(payload),
                               &length));
  /* The RESERVED_NAME of `lw` (6 bytes) is the last record before END; the
   * image has one more name, the NAME of `f`. */
  at = (uint16_t)(length - 7u);
  TEST_ASSERT_EQUAL_HEX8(FR_TEST_TIER_RECORD_RESERVED_NAME, payload[at]);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_restore(&s_runtime, payload,
                                                      length));
  tier_eval_expect("keep is 7", "ok\n");
  lw_slot = tier_reserved_slot();
  free_slot = fr_slot_count(&s_runtime);
  TEST_ASSERT_LESS_THAN(FR_PROFILE_MAX_SLOTS, free_slot);

  /* Code names a project slot that the image does not name. */
  memcpy(bad, payload, at);
  bad[at] = payload[length - 1u];
  tier_expect_refused(bad, (uint16_t)(at + 1u), FR_ERR_CORRUPT);

  /* A NAME with no BIND for its slot. */
  memcpy(bad, payload, length);
  bad[at] = FR_TEST_TIER_RECORD_NAME;
  tier_expect_refused(bad, length, FR_ERR_CORRUPT);

  /* A reserved slot with a BIND. */
  memcpy(bad, payload, length - 1u);
  bad[length - 1u] = FR_TEST_TIER_RECORD_BIND;
  bad[length] = payload[at + 1u];
  bad[length + 1u] = payload[at + 2u];
  bad[length + 2u] = FR_TEST_TIER_USER;
  bad[length + 3u] = FR_TEST_TIER_VALUE_NIL;
  bad[length + 4u] = payload[length - 1u];
  tier_expect_refused(bad, (uint16_t)(length + 5u), FR_ERR_CORRUPT);

  /* Two BINDs of one tier for one slot. */
  memcpy(bad, payload, length - 1u);
  bad[length - 1u] = FR_TEST_TIER_RECORD_BIND;
  write_u16_le(&bad[length], f_slot);
  bad[length + 2u] = FR_TEST_TIER_USER;
  bad[length + 3u] = FR_TEST_TIER_VALUE_NIL;
  bad[length + 4u] = payload[length - 1u];
  tier_expect_refused(bad, (uint16_t)(length + 5u), FR_ERR_CORRUPT);

  /* Two user BINDs for one base slot. */
  memcpy(bad, payload, length - 1u);
  for (uint8_t k = 0; k < 2; k++) {
    uint16_t at_bind = (uint16_t)(length - 1u + 5u * k);

    bad[at_bind] = FR_TEST_TIER_RECORD_BIND;
    write_u16_le(&bad[at_bind + 1u], FR_TEST_TIER_SLOT);
    bad[at_bind + 3u] = FR_TEST_TIER_USER;
    bad[at_bind + 4u] = FR_TEST_TIER_VALUE_NIL;
  }
  bad[length + 9u] = payload[length - 1u];
  tier_expect_refused(bad, (uint16_t)(length + 10u), FR_ERR_CORRUPT);

  /* One more RESERVED_NAME, refused in phase D: a slot past the slot table,
   * a length of 0 or above the limit, a NUL byte in the name. */
  memset(long_name, 'z', sizeof(long_name));
  tier_expect_refused(bad,
                      tier_add_reservation(payload, length, bad,
                                           FR_PROFILE_MAX_SLOTS, "zz", 2),
                      FR_ERR_CORRUPT);
  tier_expect_refused(
      bad, tier_add_reservation(payload, length, bad, free_slot, "zz", 0),
      FR_ERR_CORRUPT);
  tier_expect_refused(bad,
                      tier_add_reservation(payload, length, bad, free_slot,
                                           long_name, sizeof(long_name)),
                      FR_ERR_CORRUPT);
  tier_expect_refused(
      bad, tier_add_reservation(payload, length, bad, free_slot, "z\0", 2),
      FR_ERR_CORRUPT);
  /* In phase F: a slot below the first project id, a base name, a name or a
   * slot that another record has. */
  tier_expect_refused(bad,
                      tier_add_reservation(
                          payload, length, bad,
                          (fr_slot_id_t)(fr_slot_first_project_id() - 1u),
                          "zz", 2),
                      FR_ERR_CORRUPT);
  tier_expect_refused(
      bad, tier_add_reservation(payload, length, bad, free_slot, "boot", 4),
      FR_ERR_CORRUPT);
  tier_expect_refused(
      bad, tier_add_reservation(payload, length, bad, free_slot, "lw", 2),
      FR_ERR_CORRUPT);
  tier_expect_refused(
      bad, tier_add_reservation(payload, length, bad, lw_slot, "zz", 2),
      FR_ERR_CORRUPT);
  /* More NAME and RESERVED_NAME records than the name table holds: the
   * image has two, so FR_PROFILE_MAX_OVERLAY_NAMES - 1 more go one past it.
   * Phase D counts them before phase F looks for repeats. */
  used = (uint16_t)(length - 1u);
  memcpy(bad, payload, used);
  for (uint16_t i = 0; i + 2u <= FR_PROFILE_MAX_OVERLAY_NAMES; i++) {
    bad[used] = FR_TEST_TIER_RECORD_RESERVED_NAME;
    write_u16_le(&bad[used + 1u], free_slot);
    bad[used + 3u] = 2;
    bad[used + 4u] = 'z';
    bad[used + 5u] = 'z';
    used = (uint16_t)(used + 6u);
  }
  bad[used] = FR_TEST_TIER_RECORD_END;
  tier_expect_refused(bad, (uint16_t)(used + 1u), FR_ERR_CAPACITY);

  /* The same record with a free slot and a new name mounts. */
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_persist_payload_restore(
                        &s_runtime, bad,
                        tier_add_reservation(payload, length, bad, free_slot,
                                             "zz", 2)));
  TEST_ASSERT_EQUAL_UINT16(2, tier_reserved_count());
}

/* A seeded random sequence of tier commands against a model. Library words
 * lw0..lw2 return a constant; user words u0..u2 return a constant or call a
 * library word; a user word can also take the name of a library word
 * (ADR 0091). After each step: no `corrupt data (11)`, each word gives the
 * model's result, and the slot count stays bounded. */
typedef struct tier_model_t {
  bool lib_defined[3];
  int lib_value[3];
  bool redef_defined[3]; /* a user word named lwK */
  int redef_value[3];
  bool user_defined[3];
  int user_calls[3]; /* -1: a constant */
  int user_value[3];
} tier_model_t;

/* The user value of a slot hides its library value. */
static bool tier_model_word(const tier_model_t *model, int k, int *out) {
  if (model->redef_defined[k]) {
    *out = model->redef_value[k];
    return true;
  }
  if (model->lib_defined[k]) {
    *out = model->lib_value[k];
    return true;
  }
  return false;
}

static uint32_t tier_random_state;

static uint32_t tier_random(void) {
  tier_random_state = tier_random_state * 1103515245u + 12345u;
  return tier_random_state >> 16;
}

static void tier_check_model(const tier_model_t *model) {
  char line[48];
  char expected[48];
  char out[FR_REPL_OUTPUT_BYTES];

  for (int k = 0; k < 3; k++) {
    int value = 0;

    snprintf(line, sizeof(line), "lw%d:", k);
    if (tier_model_word(model, k, &value)) {
      snprintf(expected, sizeof(expected), "%d\nok\n", value);
      tier_eval_expect(line, expected);
    } else {
      TEST_ASSERT_EQUAL_MESSAGE(FR_ERR_NOT_FOUND, tier_eval_err(line), line);
    }
  }
  for (int j = 0; j < 3; j++) {
    int value = 0;

    snprintf(line, sizeof(line), "u%d:", j);
    if (!model->user_defined[j]) {
      TEST_ASSERT_EQUAL_MESSAGE(FR_ERR_NOT_FOUND, tier_eval_err(line), line);
    } else if (model->user_calls[j] < 0) {
      snprintf(expected, sizeof(expected), "%d\nok\n", model->user_value[j]);
      tier_eval_expect(line, expected);
    } else if (tier_model_word(model, model->user_calls[j], &value)) {
      snprintf(expected, sizeof(expected), "%d\nok\n", value);
      tier_eval_expect(line, expected);
    } else {
      TEST_ASSERT_EQUAL_MESSAGE(
          FR_ERR_TYPE, fr_repl_eval_line(&s_runtime, line, out,
                                         (uint16_t)sizeof(out)),
          line);
    }
  }
  TEST_ASSERT_LESS_OR_EQUAL(fr_slot_first_project_id() + 8u,
                            fr_slot_count(&s_runtime));
}

/* A definition answers `ok`, after a notice when it replaces a word. */
static void tier_define(const char *line) {
  char out[FR_REPL_OUTPUT_BYTES];
  size_t used = 0;

  TEST_ASSERT_EQUAL_MESSAGE(
      FR_OK, fr_repl_eval_line(&s_runtime, line, out, (uint16_t)sizeof(out)),
      line);
  used = strlen(out);
  TEST_ASSERT_TRUE_MESSAGE(used >= 3 && strcmp(&out[used - 3], "ok\n") == 0,
                           line);
}

static void tier_run_random_sequence(uint32_t seed, int steps) {
  tier_model_t current = {0};
  tier_model_t saved = {0};
  bool library_mode = false;
  bool have_image = false;
  char line[48];

  tier_random_state = seed;
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  for (int step = 0; step < steps; step++) {
    uint32_t command = tier_random() % 10u;

    switch (command) {
    case 0:
      tier_eval_expect("install-library", "ok\n");
      memset(current.lib_defined, 0, sizeof(current.lib_defined));
      saved = current;
      have_image = true;
      library_mode = true;
      break;
    case 1:
    case 2:
      if (library_mode) {
        int k = (int)(tier_random() % 3u);
        int v = (int)(tier_random() % 100u);

        snprintf(line, sizeof(line), "lw%d is fn [ %d ]", k, v);
        tier_define(line);
        /* A library definition replaces a user value (ADR 0091). */
        current.lib_defined[k] = true;
        current.lib_value[k] = v;
        current.redef_defined[k] = false;
        saved = current;
        have_image = true;
      } else if (tier_random() % 4u == 0) {
        int k = (int)(tier_random() % 3u);
        int v = (int)(tier_random() % 100u);

        snprintf(line, sizeof(line), "lw%d is fn [ %d ]", k, v);
        tier_define(line);
        current.redef_defined[k] = true;
        current.redef_value[k] = v;
      } else {
        int j = (int)(tier_random() % 3u);
        int k = (int)(tier_random() % 4u) - 1;
        int v = (int)(tier_random() % 100u);

        if (k < 0) {
          snprintf(line, sizeof(line), "u%d is fn [ %d ]", j, v);
          tier_define(line);
        } else {
          snprintf(line, sizeof(line), "u%d is fn [ lw%d: ]", j, k);
          if (!current.lib_defined[k] && !current.redef_defined[k]) {
            TEST_ASSERT_EQUAL_MESSAGE(FR_ERR_NOT_FOUND, tier_eval_err(line),
                                      line);
            break;
          }
          tier_define(line);
        }
        current.user_defined[j] = true;
        current.user_calls[j] = k;
        current.user_value[j] = v;
      }
      break;
    case 3:
      tier_eval_expect("install-user", "ok\n");
      library_mode = false;
      break;
    case 4:
      tier_eval_expect("wipe-user", "ok\n");
      memset(current.user_defined, 0, sizeof(current.user_defined));
      memset(current.redef_defined, 0, sizeof(current.redef_defined));
      saved = current;
      have_image = true;
      break;
    case 5:
      tier_eval_expect("save", "ok\n");
      saved = current;
      have_image = true;
      break;
    case 6:
      if (have_image) {
        tier_eval_expect("restore", "ok\n");
        current = saved;
      } else {
        TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND, tier_eval_err("restore"));
      }
      break;
    case 7:
      tier_eval_expect("clear", "ok\n");
      current = saved;
      break;
    case 8: {
      /* A restart; before the first save there is no image. */
      fr_err_t err = FR_OK;

      TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
      err = fr_persist_restore_library(&s_runtime);
      TEST_ASSERT_TRUE(err == FR_OK || err == FR_ERR_NOT_FOUND);
      err = fr_persist_restore_user(&s_runtime);
      TEST_ASSERT_TRUE(err == FR_OK || err == FR_ERR_NOT_FOUND);
      current = saved;
      library_mode = false;
      break;
    }
    default:
      if (tier_random() % 8u == 0) {
        tier_eval_expect("dangerous.wipe", "ok\n");
        memset(&current, 0, sizeof(current));
        saved = current;
        have_image = false;
        library_mode = false;
      }
      break;
    }
    tier_check_model(&current);
  }
}

static void test_random_tier_sequences_keep_the_model(void) {
  tier_run_random_sequence(1u, 300);
  tier_run_random_sequence(2026u, 300);
  tier_run_random_sequence(89u, 300);
}

/* A body nested in a word (an `every` body that never ran) keeps the
 * reservation: the encoder reaches it through the word's code. */
static void test_a_nested_body_keeps_a_reservation(void) {
  fr_platform_persist_clear();
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("install-library", "ok\n");
  tier_eval_expect("lw is fn [ 42 ]", "ok\n");
  tier_eval_expect("install-user", "ok\n");
  tier_eval_expect("to start [ every 1000 [ lw: ] ]", "ok\n");
  tier_eval_expect("install-library", "ok\n");
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  tier_boot();
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
}

/* A reserved name counts in the name table and the slot table. While it is
 * reserved, the note of the table that fills first says so; after a
 * definition takes the name back, the note is the plain one. */
static void test_full_table_with_a_reservation_gives_the_note(void) {
  char line[48];
  char out[FR_REPL_OUTPUT_BYTES];
  uint16_t project_slots =
      (uint16_t)(FR_PROFILE_MAX_SLOTS - fr_slot_first_project_id());
  uint16_t room = project_slots < FR_PROFILE_MAX_OVERLAY_NAMES
                      ? project_slots
                      : FR_PROFILE_MAX_OVERLAY_NAMES;
  uint16_t names = 0;

  tier_reinstall_with_called_word();
  tier_eval_expect("install-user", "ok\n");
  for (uint16_t i = 2; i < room; i++) {
    snprintf(line, sizeof(line), "x%u is %u", (unsigned)i, (unsigned)i);
    tier_eval_expect(line, "ok\n");
  }
  names = fr_slot_project_name_count(&s_runtime);
  TEST_ASSERT_EQUAL(FR_ERR_CAPACITY,
                    fr_repl_eval_line(&s_runtime, "n is fn [ 1 ]", out,
                                      (uint16_t)sizeof(out)));
  TEST_ASSERT_NOT_NULL(strstr(out, "names of removed words count too"));
  TEST_ASSERT_EQUAL_UINT16(names, fr_slot_project_name_count(&s_runtime));
  tier_eval_expect("lw is fn [ 43 ]", "ok\n");
  TEST_ASSERT_EQUAL(FR_ERR_CAPACITY,
                    fr_repl_eval_line(&s_runtime, "n is fn [ 1 ]", out,
                                      (uint16_t)sizeof(out)));
  TEST_ASSERT_NULL(strstr(out, "names of removed words"));
}

static void test_each_slot_opcode_names_its_slot(void) {
  static const uint8_t ops[] = {
      FR_OP_LOAD_SLOT,      FR_OP_STORE_SLOT,          FR_OP_CALL_SLOT,
      FR_OP_CALL_NATIVE_SLOT, FR_OP_CALL_SLOT_ARG,     FR_OP_LOAD_CELL,
      FR_OP_STORE_CELL,     FR_OP_LOAD_CELL_DYNAMIC,   FR_OP_STORE_CELL_DYNAMIC,
  };

  for (uint8_t i = 0; i < (uint8_t)sizeof(ops); i++) {
    uint8_t bytes[] = {FR_INSTRUCTION_FORMAT_VERSION, 2, ops[i], 0x11, 0x00,
                       0, 0, FR_OP_RETURN};
    fr_instruction_stream_t view;
    fr_slot_id_t slot_id = 0;

    TEST_ASSERT_EQUAL(FR_OK, fr_instruction_stream_init(
                                 &view, bytes, (uint16_t)sizeof(bytes)));
    TEST_ASSERT_EQUAL(FR_OK, fr_instruction_slot_ref_at(&view, 2, &slot_id));
    TEST_ASSERT_EQUAL_UINT16(0x0011, slot_id);
  }
  {
    uint8_t bytes[] = {FR_INSTRUCTION_FORMAT_VERSION, 2, FR_OP_PUSH_NIL,
                       FR_OP_RETURN};
    fr_instruction_stream_t view;
    fr_slot_id_t slot_id = 0;

    TEST_ASSERT_EQUAL(FR_OK, fr_instruction_stream_init(
                                 &view, bytes, (uint16_t)sizeof(bytes)));
    TEST_ASSERT_EQUAL(FR_ERR_NOT_FOUND,
                      fr_instruction_slot_ref_at(&view, 2, &slot_id));
  }
}
#endif

static void test_repl_install_library_replies_ok(void) {
  char out[FR_REPL_OUTPUT_BYTES];

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_repl_eval_line(&s_runtime, "install-library", out,
                                             (uint16_t)sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", out);
}

static void test_repl_install_user_replies_ok(void) {
  char out[FR_REPL_OUTPUT_BYTES];

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_repl_eval_line(&s_runtime, "install-user", out,
                                             (uint16_t)sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("ok\n", out);
}

#if FR_FEATURE_BUFFERS && FR_FEATURE_CELLS && FR_FEATURE_EVENTS &&          \
    FR_PROFILE_MAX_OVERLAY_NAMES > 0
/* The golden image of payload 6 and envelope 3: one record of each kind,
 * in the order of a full save. The first code id, the first project slot
 * and the native id of `millis` come from the profile. Each other byte is
 * written here by hand. */
enum {
  GOLDEN_CODE,
  GOLDEN_BUFFER,
  GOLDEN_SHAPE,
  GOLDEN_TEXT,
  GOLDEN_RECORD,
  GOLDEN_CELLS,
  GOLDEN_BIND_CODE,
  GOLDEN_BIND_NATIVE,
  GOLDEN_BIND_BUFFER,
  GOLDEN_BIND_CELLS,
  GOLDEN_NAME_CODE,
  GOLDEN_NAME_NATIVE,
  GOLDEN_NAME_BUFFER,
  GOLDEN_NAME_CELLS,
  GOLDEN_EVENT,
  GOLDEN_RESERVED,
  GOLDEN_END,
  GOLDEN_RECORDS
};

typedef struct golden_record_t {
  uint8_t bytes[24];
  uint8_t length;
} golden_record_t;

#define GOLDEN_U16(v) (uint8_t)((v) & 0xffu), (uint8_t)(((v) >> 8) & 0xffu)

/* Slots: the word `lw` (library), `nat`, `buf`, `tbl`, then the reserved
 * name `old`. Objects: BUFFER 0, RECORD_SHAPE 1, TEXT 2, RECORD 3,
 * CELLS 4. */
static void golden_records(golden_record_t out[GOLDEN_RECORDS]) {
  uint16_t c0 = s_runtime.code.base_image_count;
  fr_slot_id_t s = fr_slot_first_project_id();
  fr_tagged_t millis = 0;
  fr_native_id_t n = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, FR_SLOT_MILLIS, &millis));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_native_id(millis, &n));
  {
    const golden_record_t records[GOLDEN_RECORDS] = {
        /* CODE: id, 7 instruction bytes (format 3, header 3, arity 1,
         * LOAD_SLOT of `old`, RETURN), then the name tail "n". */
        {{1, GOLDEN_U16(c0), 7, 0, 3, 3, 1,
          FR_OP_LOAD_SLOT, GOLDEN_U16(s + 4u), FR_OP_RETURN, 2, 0, 'n', 0},
         16},
        /* BUFFER 0: capacity 8, contents "hi". */
        {{10, 0, 0, 8, 0, 2, 0, 'h', 'i'}, 9},
        /* RECORD_SHAPE 1: P [ a, b ]. */
        {{6, 1, 0, 1, 0, 'P', 2, 0, 1, 0, 'a', 1, 0, 'b'}, 14},
        /* TEXT 2: "ok". */
        {{5, 2, 0, 2, 0, 'o', 'k'}, 7},
        /* RECORD 3: P with OBJECT 2 and INT 7. */
        {{7, 3, 0, 1, 0, 2, 0, 6, 2, 0, 3, 7, 0, 0, 0}, 15},
        /* CELLS 4: NIL, FALSE, TRUE, OBJECT 3. */
        {{4, 4, 0, 4, 0, 0, 1, 2, 6, 3, 0}, 11},
        /* BIND: `lw` library CODE, then user NATIVE, BUFFER and CELLS. */
        {{2, GOLDEN_U16(s), 1, 4, GOLDEN_U16(c0)}, 7},
        {{2, GOLDEN_U16(s + 1u), 2, 5, GOLDEN_U16(n)}, 7},
        {{2, GOLDEN_U16(s + 2u), 2, 6, 0, 0}, 7},
        {{2, GOLDEN_U16(s + 3u), 2, 6, 4, 0}, 7},
        /* NAME, in the order of the name table. */
        {{3, GOLDEN_U16(s), 2, 'l', 'w'}, 6},
        {{3, GOLDEN_U16(s + 1u), 3, 'n', 'a', 't'}, 7},
        {{3, GOLDEN_U16(s + 2u), 3, 'b', 'u', 'f'}, 7},
        {{3, GOLDEN_U16(s + 3u), 3, 't', 'b', 'l'}, 7},
        /* EVENT: every 50 ms, no debounce, body CODE. */
        {{8, 4, 50, 0, 0, 0, GOLDEN_U16(c0)}, 8},
        /* RESERVED_NAME: `old`, which the CODE reads. */
        {{9, GOLDEN_U16(s + 4u), 3, 'o', 'l', 'd'}, 7},
        {{0xff}, 1},
    };

    memcpy(out, records, sizeof(records));
  }
}

static uint16_t golden_payload(const golden_record_t records[GOLDEN_RECORDS],
                               uint8_t *out) {
  static const uint8_t preamble[] = {'F', 'R', 'P', 'O', 6};
  uint16_t used = (uint16_t)sizeof(preamble);

  memcpy(out, preamble, sizeof(preamble));
  for (int i = 0; i < GOLDEN_RECORDS; i++) {
    memcpy(&out[used], records[i].bytes, records[i].length);
    used = (uint16_t)(used + records[i].length);
  }
  return used;
}

static void golden_write_u32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xffu);
  p[1] = (uint8_t)((v >> 8) & 0xffu);
  p[2] = (uint8_t)((v >> 16) & 0xffu);
  p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* A v0.1.22 image (envelope 2, payload 5) answers other release (27) at the
 * boot mount, and it stays in storage: a second boot answers 27 again. A
 * save after the program is sent again writes an image that mounts. */
static void test_v0122_image_answers_other_release(void) {
  static const uint8_t payload[] = {'F', 'R', 'P', 'O', 5, 0xff};
  uint8_t image[FR_PERSIST_HEADER_BYTES + sizeof(payload)];
  uint32_t crc = 0;

  memcpy(&image[FR_PERSIST_HEADER_BYTES], payload, sizeof(payload));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               image, sizeof(payload),
                               fr_crc32(payload, sizeof(payload))));
  image[4] = 2;
  memset(&image[FR_PERSIST_HEADER_CRC_OFFSET], 0, 4);
  crc = fr_crc32(image, FR_PERSIST_HEADER_BYTES);
  golden_write_u32(&image[FR_PERSIST_HEADER_CRC_OFFSET], crc);
  TEST_ASSERT_EQUAL(FR_OK, test_persist_commit_image(image, sizeof(image)));
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_OTHER_RELEASE,
                    fr_persist_restore_library(&s_runtime));
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_OTHER_RELEASE,
                    fr_persist_restore_library(&s_runtime));
  tier_eval_expect("keep is 7", "ok\n");
  tier_eval_expect("save", "ok\n");
  tier_boot();
  tier_eval_expect("keep", "7\nok\n");
}

/* Envelope 3, phase E: a stored length below 32 is damaged; the version
 * comes before the CRCs, so another release answers 27 also with a bad
 * header CRC; with only a damaged image in storage, a mount answers 11. */
static void test_envelope_3_refusals(void) {
  golden_record_t records[GOLDEN_RECORDS];
  uint8_t image[FR_PERSIST_HEADER_BYTES + 256];
  fr_persist_format_info_t info = {0};
  uint16_t length = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  golden_records(records);
  length = golden_payload(records, &image[FR_PERSIST_HEADER_BYTES]);
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               image, length,
                               fr_crc32(&image[FR_PERSIST_HEADER_BYTES],
                                        length)));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT,
                    fr_persist_format_validate(image, 31, &info));
  image[4] = 2;
  image[FR_PERSIST_HEADER_CRC_OFFSET] ^= 1u;
  TEST_ASSERT_EQUAL(FR_ERR_OTHER_RELEASE,
                    fr_persist_format_read_header(image, &info));
  image[4] = 3;
  image[FR_PERSIST_HEADER_CRC_OFFSET] ^= 1u;
  image[FR_PERSIST_HEADER_BYTES + 5u] ^= 1u;
  TEST_ASSERT_EQUAL(FR_OK, test_persist_commit_image(
                               image, (uint16_t)(FR_PERSIST_HEADER_BYTES +
                                                 length)));
  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  TEST_ASSERT_EQUAL(FR_ERR_CORRUPT, fr_persist_restore_library(&s_runtime));
}

static void test_golden_payload_6_decodes_and_encodes_again(void) {
  golden_record_t records[GOLDEN_RECORDS];
  uint8_t payload[256];
  uint8_t again[256];
  uint8_t header[FR_PERSIST_HEADER_BYTES];
  uint8_t expected[FR_PERSIST_HEADER_BYTES] = {'F', 'R', 'P', 'H', 3, 32};
  uint16_t length = 0;
  uint16_t again_length = 0;
  fr_slot_id_t s = fr_slot_first_project_id();
  fr_slot_id_t slot_id = 0;
  fr_tagged_t value = 0;
  fr_tagged_t other = 0;
  fr_code_object_id_t code_id = 0;
  fr_object_id_t object_id = 0;
  fr_object_id_t shape_id = 0;
  fr_record_name_t name = {0};
  const uint8_t *bytes = NULL;
  const char *names = NULL;
  uint16_t count = 0;
  uint16_t capacity = 0;
  fr_int_t number = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  golden_records(records);
  length = golden_payload(records, payload);
  TEST_ASSERT_EQUAL(FR_OK,
                    fr_persist_payload_restore(&s_runtime, payload, length));

  /* `lw`: the library CODE with its parameter name. */
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "lw", &slot_id));
  TEST_ASSERT_EQUAL_UINT16(s, slot_id);
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, s, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_code_object_id(value, &code_id));
  TEST_ASSERT_EQUAL_UINT16(s_runtime.code.base_image_count, code_id);
  TEST_ASSERT_EQUAL(FR_INSTALL_TIER_LIBRARY, s_runtime.slots.base_tier[s]);
  TEST_ASSERT_EQUAL(FR_OK, fr_code_get_param_names(&s_runtime, code_id, &names,
                                                   &count));
  TEST_ASSERT_EQUAL_UINT16(2, count);
  TEST_ASSERT_EQUAL_MEMORY("n", names, 2);
  /* `nat`: the native `millis`. */
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_id_for_name(&s_runtime, "nat", &slot_id));
  TEST_ASSERT_EQUAL_UINT16(s + 1u, slot_id);
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, s + 1u, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, FR_SLOT_MILLIS, &other));
  TEST_ASSERT_EQUAL_HEX32(other, value);
  /* `buf`: capacity 8, contents "hi". */
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, s + 2u, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_object_id(value, &object_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_buffer_view(&s_runtime, object_id, &bytes, &count,
                                          &capacity));
  TEST_ASSERT_EQUAL_UINT16(8, capacity);
  TEST_ASSERT_EQUAL_UINT16(2, count);
  TEST_ASSERT_EQUAL_MEMORY("hi", bytes, 2);
  /* `tbl`: NIL, FALSE, TRUE and the record P with "ok" and 7. */
  TEST_ASSERT_EQUAL(FR_OK, fr_slot_read(&s_runtime, s + 3u, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_object_id(value, &object_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_cells_read(&s_runtime, object_id, 0, &value));
  TEST_ASSERT_TRUE(fr_tagged_is_nil(value));
  TEST_ASSERT_EQUAL(FR_OK, fr_cells_read(&s_runtime, object_id, 1, &value));
  TEST_ASSERT_TRUE(fr_tagged_is_false(value));
  TEST_ASSERT_EQUAL(FR_OK, fr_cells_read(&s_runtime, object_id, 2, &value));
  TEST_ASSERT_TRUE(fr_tagged_is_true(value));
  TEST_ASSERT_EQUAL(FR_OK, fr_cells_read(&s_runtime, object_id, 3, &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_object_id(value, &object_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_record_view(&s_runtime, object_id, &shape_id,
                                          &count));
  TEST_ASSERT_EQUAL(FR_OK, fr_record_shape_view(&s_runtime, shape_id, &name,
                                                &count));
  TEST_ASSERT_EQUAL_UINT16(2, count);
  TEST_ASSERT_EQUAL_MEMORY("P", name.bytes, 1);
  TEST_ASSERT_EQUAL(FR_OK, fr_record_read_index(&s_runtime, object_id, 0,
                                                &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_object_id(value, &shape_id));
  TEST_ASSERT_EQUAL(FR_OK, fr_text_view(&s_runtime, shape_id, &bytes, &count));
  TEST_ASSERT_EQUAL_UINT16(2, count);
  TEST_ASSERT_EQUAL_MEMORY("ok", bytes, 2);
  TEST_ASSERT_EQUAL(FR_OK, fr_record_read_index(&s_runtime, object_id, 1,
                                                &value));
  TEST_ASSERT_EQUAL(FR_OK, fr_tagged_decode_int(value, &number));
  TEST_ASSERT_EQUAL_INT(7, number);
  /* The event and the reserved name. */
  TEST_ASSERT_EQUAL(FR_EVENT_KIND_EVERY, s_runtime.events.entries[0].kind);
  TEST_ASSERT_EQUAL_UINT16(50, s_runtime.events.entries[0].source);
  TEST_ASSERT_EQUAL_UINT16(0, s_runtime.events.entries[0].debounce_ms);
  TEST_ASSERT_EQUAL_UINT16(code_id, s_runtime.events.entries[0].body);
  TEST_ASSERT_EQUAL_UINT16(1, tier_reserved_count());
  TEST_ASSERT_EQUAL_UINT16(s + 4u, tier_reserved_slot());

  /* The same runtime encodes the same bytes, and the header holds them. */
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_payload_encode(&s_runtime, again,
                                                     (uint16_t)sizeof(again),
                                                     &again_length));
  TEST_ASSERT_EQUAL_UINT16(length, again_length);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, again, length);
  TEST_ASSERT_EQUAL_HEX8(0xff, again[again_length - 1u]);
  golden_write_u32(&expected[8], fr_profile_hash());
  golden_write_u32(&expected[12], 1);
  golden_write_u32(&expected[16], length);
  golden_write_u32(&expected[20], fr_crc32(payload, length));
  golden_write_u32(&expected[24], fr_crc32(expected, FR_PERSIST_HEADER_BYTES));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_build_header(
                               header, length, fr_crc32(payload, length)));
  TEST_ASSERT_EQUAL(FR_OK, fr_persist_format_stamp_generation(header, 1));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, header, FR_PERSIST_HEADER_BYTES);
}

/* One change to the golden image: a field of one record, or a whole
 * record. */
typedef struct golden_change_t {
  int8_t record;
  uint8_t offset;
  uint8_t width; /* 1 or 2; 0 replaces the record with `bytes` */
  uint16_t value;
  const uint8_t *bytes;
  uint8_t length;
} golden_change_t;

typedef struct golden_case_t {
  const char *name;
  fr_err_t expected;
  golden_change_t changes[3];
} golden_case_t;

#define GOLDEN_SET(r, o, w, v) {(r), (o), (w), (v), NULL, 0}
#define GOLDEN_REPLACE(r, b) {(r), 0, 0, 0, (b), (uint8_t)sizeof(b)}

/* Each refused image leaves the runtime as it was: the name, slot, code,
 * object and event counts, the Text pool use and the word `keep` (7). */
static void golden_expect_refused(const char *name, const uint8_t *payload,
                                  uint16_t length, fr_err_t expected) {
  const uint16_t before[] = {
      fr_slot_project_name_count(&s_runtime), fr_slot_count(&s_runtime),
      s_runtime.code.count,                   s_runtime.objects.count,
      s_runtime.objects.used_text_bytes,      s_runtime.events.active_count};

  TEST_ASSERT_EQUAL_MESSAGE(expected,
                            fr_persist_payload_restore(&s_runtime, payload,
                                                       length),
                            name);
  {
    const uint16_t after[] = {
        fr_slot_project_name_count(&s_runtime), fr_slot_count(&s_runtime),
        s_runtime.code.count,                   s_runtime.objects.count,
        s_runtime.objects.used_text_bytes,      s_runtime.events.active_count};

    TEST_ASSERT_EQUAL_UINT16_ARRAY_MESSAGE(before, after, 6, name);
  }
  tier_eval_expect("keep", "7\nok\n");
}


static void test_golden_payload_6_refusals(void) {
  uint16_t c0 = 0;
  fr_slot_id_t s = fr_slot_first_project_id();
  uint8_t payload[1024];
  uint16_t length = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("keep is 7", "ok\n");
  c0 = s_runtime.code.base_image_count;
  {
    /* CODE records that a field change cannot make. */
    const uint8_t header_above_length[] = {
        1, GOLDEN_U16(c0), 3, 0, FR_INSTRUCTION_FORMAT_VERSION, 4, 1, 0, 0};
    const uint8_t too_many_locals[] = {
        1, GOLDEN_U16(c0), 8, 0, FR_INSTRUCTION_FORMAT_VERSION, 4, 1,
        FR_PROFILE_MAX_STACK_DEPTH, FR_OP_LOAD_SLOT, GOLDEN_U16(s + 4u),
        FR_OP_RETURN, 2, 0, 'n', 0};
    /* The instructions end after one of the two bytes of the slot. */
    const uint8_t cut_operand[] = {1, GOLDEN_U16(c0), 5, 0,
                                   FR_INSTRUCTION_FORMAT_VERSION, 3, 1,
                                   FR_OP_LOAD_SLOT,
                                   (uint8_t)((s + 4u) & 0xffu), 2, 0, 'n', 0};
    const uint8_t pushes_itself[] = {
        1, GOLDEN_U16(c0), 10, 0, FR_INSTRUCTION_FORMAT_VERSION, 3, 1,
        FR_OP_PUSH_CODE_ID, GOLDEN_U16(c0), FR_OP_LOAD_SLOT, GOLDEN_U16(s + 4u),
        FR_OP_RETURN, 2, 0, 'n', 0};
    const uint8_t pushes_a_buffer[] = {
        1, GOLDEN_U16(c0), 10, 0, FR_INSTRUCTION_FORMAT_VERSION, 3, 1,
        FR_OP_PUSH_OBJECT_ID, 0, 0, FR_OP_LOAD_SLOT, GOLDEN_U16(s + 4u),
        FR_OP_RETURN, 2, 0, 'n', 0};
    const golden_case_t cases[] = {
        /* The end record and the tags. */
        {"another tag", FR_ERR_CORRUPT, {GOLDEN_SET(GOLDEN_END, 0, 1, 0x0b)}},
        /* Values. */
        {"another value kind", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 5, 1, 7)}},
        {"an int above the range", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 14, 1, 0x40)}},
        {"a code value in cells", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 5, 1, 4)}},
        {"a native value in a record", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 7, 1, 5)}},
        {"a shape in cells", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 9, 2, 1)}},
        {"a record names itself", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 8, 2, 3)}},
        {"a bind to absent code", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_BIND_CODE, 5, 2, (uint16_t)(c0 + 1u))}},
        {"a bind to a native past the base", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_BIND_NATIVE, 5, 2, 0xffff)}},
        {"a bind to an absent object", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_BIND_BUFFER, 5, 2, 9)}},
        /* CODE, phase D. */
        {"a code id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CODE, 1, 2, 0xffff)}},
        {"instruction format 2", FR_ERR_UNSUPPORTED,
         {GOLDEN_SET(GOLDEN_CODE, 5, 1, 2)}},
        {"instruction format 4", FR_ERR_UNSUPPORTED,
         {GOLDEN_SET(GOLDEN_CODE, 5, 1, 4)}},
        {"header size 1", FR_ERR_INVALID, {GOLDEN_SET(GOLDEN_CODE, 6, 1, 1)}},
        {"header size 5", FR_ERR_INVALID, {GOLDEN_SET(GOLDEN_CODE, 6, 1, 5)}},
        {"header size above the length", FR_ERR_INVALID,
         {GOLDEN_REPLACE(GOLDEN_CODE, header_above_length)}},
        {"arity above the stack", FR_ERR_RANGE,
         {GOLDEN_SET(GOLDEN_CODE, 7, 1, FR_PROFILE_MAX_STACK_DEPTH + 1)}},
        {"arity and locals above the stack", FR_ERR_RANGE,
         {GOLDEN_REPLACE(GOLDEN_CODE, too_many_locals)}},
        /* CODE, phase F. */
        {"an unknown opcode", FR_ERR_INVALID,
         {GOLDEN_SET(GOLDEN_CODE, 11, 1, 0xee)}},
        {"a cut operand", FR_ERR_INVALID,
         {GOLDEN_REPLACE(GOLDEN_CODE, cut_operand)}},
        {"a slot operand past the table", FR_ERR_RANGE,
         {GOLDEN_SET(GOLDEN_CODE, 9, 2, 0xffff)}},
        {"code that pushes itself", FR_ERR_CORRUPT,
         {GOLDEN_REPLACE(GOLDEN_CODE, pushes_itself)}},
        {"code that pushes a buffer", FR_ERR_CORRUPT,
         {GOLDEN_REPLACE(GOLDEN_CODE, pushes_a_buffer)}},
        {"a gap in the code ids", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CODE, 1, 2, (uint16_t)(c0 + 1u)),
          GOLDEN_SET(GOLDEN_BIND_CODE, 5, 2, (uint16_t)(c0 + 1u)),
          GOLDEN_SET(GOLDEN_EVENT, 6, 2, (uint16_t)(c0 + 1u))}},
        /* BIND and NAME. */
        {"a bind slot past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_BIND_NATIVE, 1, 2, 0xffff)}},
        {"a name slot past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 1, 2, 0xffff)}},
        {"an empty name", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 3, 1, 0)}},
        {"a name above the limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 3, 1, FR_PROFILE_MAX_NAME_BYTES + 1)}},
        {"a name with NUL", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 4, 1, 0)}},
        {"a name on a base slot", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 1, 2, (uint16_t)(s - 1u))}},
        {"a base name", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 4, 1, 'o'),
          GOLDEN_SET(GOLDEN_NAME_NATIVE, 5, 1, 'n'),
          GOLDEN_SET(GOLDEN_NAME_NATIVE, 6, 1, 'e')}},
        {"a name twice", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 4, 1, 'b'),
          GOLDEN_SET(GOLDEN_NAME_NATIVE, 5, 1, 'u'),
          GOLDEN_SET(GOLDEN_NAME_NATIVE, 6, 1, 'f')}},
        {"a slot with two names", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_NAME_NATIVE, 1, 2, (uint16_t)(s + 2u))}},
        /* CELLS, TEXT, BUFFER, RECORD_SHAPE and RECORD, phase D. */
        {"a cells id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 1, 2, 0xffff)}},
        {"a cells id taken", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 1, 2, 0)}},
        {"cells of length 0", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 3, 2, 0)}},
        {"cells above the length limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 3, 2, FR_PROFILE_MAX_CELL_LENGTH + 1)}},
        {"a text id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_TEXT, 1, 2, 0xffff)}},
        {"a text id taken", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_TEXT, 1, 2, 0)}},
        {"a text above the length limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_TEXT, 3, 2, FR_PROFILE_MAX_TEXT_LENGTH + 1)}},
        {"a buffer id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_BUFFER, 1, 2, 0xffff)}},
        {"a shape id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 1, 2, 0xffff)}},
        {"a shape id taken", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 1, 2, 0)}},
        {"an empty shape name", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 3, 2, 0)}},
        {"a shape name above the limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 3, 2, FR_PROFILE_MAX_NAME_BYTES + 1)}},
        {"a shape name with NUL", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 5, 1, 0)}},
        {"a shape name with a dot", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 5, 1, '.')}},
        {"no fields", FR_ERR_CORRUPT, {GOLDEN_SET(GOLDEN_SHAPE, 6, 2, 0)}},
        {"fields above the limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 6, 2,
                     FR_PROFILE_MAX_RECORD_FIELDS_PER_SHAPE + 1)}},
        {"an empty field name", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 8, 2, 0)}},
        {"a field name above the limit", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 8, 2, FR_PROFILE_MAX_NAME_BYTES + 1)}},
        {"a field name with NUL", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 10, 1, 0)}},
        {"a field name with a dot", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 10, 1, '.')}},
        {"a field name twice", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_SHAPE, 13, 1, 'a')}},
        {"a record id past the table", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 1, 2, 0xffff)}},
        {"a record id taken", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 1, 2, 0)}},
        {"a record of a text", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 3, 2, 2)}},
        {"a record with too few values", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_RECORD, 5, 2, 1)}},
        /* EVENT. */
        {"event kind 0", FR_ERR_CORRUPT, {GOLDEN_SET(GOLDEN_EVENT, 1, 1, 0)}},
        {"event kind 8", FR_ERR_CORRUPT, {GOLDEN_SET(GOLDEN_EVENT, 1, 1, 8)}},
        {"an event body that is absent", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_EVENT, 6, 2, (uint16_t)(c0 + 1u))}},
        /* Image-wide. */
        {"a gap in the object ids", FR_ERR_CORRUPT,
         {GOLDEN_SET(GOLDEN_CELLS, 1, 2, 5),
          GOLDEN_SET(GOLDEN_BIND_CELLS, 5, 2, 5)}},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      golden_record_t records[GOLDEN_RECORDS];

      golden_records(records);
      /* An empty entry (no width and no bytes) ends the list. */
      for (int j = 0; j < 3 && (cases[i].changes[j].width > 0 ||
                                cases[i].changes[j].bytes != NULL);
           j++) {
        const golden_change_t *change = &cases[i].changes[j];
        golden_record_t *record = &records[change->record];

        if (change->width == 0) {
          memcpy(record->bytes, change->bytes, change->length);
          record->length = change->length;
        } else {
          record->bytes[change->offset] = (uint8_t)(change->value & 0xffu);
          if (change->width == 2) {
            record->bytes[change->offset + 1u] =
                (uint8_t)(change->value >> 8);
          }
        }
      }
      length = golden_payload(records, payload);
      golden_expect_refused(cases[i].name, payload, length,
                            cases[i].expected);
    }
  }
}

/* The refusals that change the order or the number of records. Each image
 * is the golden image with records added or moved. */
static uint16_t golden_with(const int order[], int order_length,
                            const uint8_t *extra, uint16_t extra_length,
                            uint8_t *out) {
  golden_record_t records[GOLDEN_RECORDS];
  uint16_t used = 5;

  golden_records(records);
  memcpy(out, "FRPO\x06", 5);
  for (int i = 0; i < order_length; i++) {
    memcpy(&out[used], records[order[i]].bytes, records[order[i]].length);
    used = (uint16_t)(used + records[order[i]].length);
  }
  if (extra_length > 0) {
    memcpy(&out[used], extra, extra_length);
    used = (uint16_t)(used + extra_length);
  }
  out[used] = 0xff;
  return (uint16_t)(used + 1u);
}

static void test_golden_payload_6_structure_refusals(void) {
  /* Every golden record but END, in the order of a full save. */
  static const int full[] = {
      GOLDEN_CODE,        GOLDEN_BUFFER,      GOLDEN_SHAPE,
      GOLDEN_TEXT,        GOLDEN_RECORD,      GOLDEN_CELLS,
      GOLDEN_BIND_CODE,   GOLDEN_BIND_NATIVE, GOLDEN_BIND_BUFFER,
      GOLDEN_BIND_CELLS,  GOLDEN_NAME_CODE,   GOLDEN_NAME_NATIVE,
      GOLDEN_NAME_BUFFER, GOLDEN_NAME_CELLS,  GOLDEN_EVENT,
      GOLDEN_RESERVED};
  static const int text_after_record[] = {
      GOLDEN_CODE,        GOLDEN_BUFFER,      GOLDEN_SHAPE,
      GOLDEN_RECORD,      GOLDEN_TEXT,        GOLDEN_CELLS,
      GOLDEN_BIND_CODE,   GOLDEN_BIND_NATIVE, GOLDEN_BIND_BUFFER,
      GOLDEN_BIND_CELLS,  GOLDEN_NAME_CODE,   GOLDEN_NAME_NATIVE,
      GOLDEN_NAME_BUFFER, GOLDEN_NAME_CELLS,  GOLDEN_EVENT,
      GOLDEN_RESERVED};
  static const int cells_before_record[] = {
      GOLDEN_CODE,        GOLDEN_BUFFER,      GOLDEN_SHAPE,
      GOLDEN_TEXT,        GOLDEN_CELLS,       GOLDEN_RECORD,
      GOLDEN_BIND_CODE,   GOLDEN_BIND_NATIVE, GOLDEN_BIND_BUFFER,
      GOLDEN_BIND_CELLS,  GOLDEN_NAME_CODE,   GOLDEN_NAME_NATIVE,
      GOLDEN_NAME_BUFFER, GOLDEN_NAME_CELLS,  GOLDEN_EVENT,
      GOLDEN_RESERVED};
  enum { FULL = sizeof(full) / sizeof(full[0]) };
  static uint8_t payload[4096];
  static uint8_t extra[3600];
  golden_record_t records[GOLDEN_RECORDS];
  fr_slot_id_t s = fr_slot_first_project_id();
  uint16_t length = 0;
  uint16_t used = 0;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("keep is 7", "ok\n");
  golden_records(records);

  /* The preamble and the end. */
  length = golden_with(full, FULL, NULL, 0, payload);
  payload[0] = 'X';
  golden_expect_refused("another magic", payload, length, FR_ERR_CORRUPT);
  length = golden_with(full, FULL, NULL, 0, payload);
  payload[4] = 5;
  golden_expect_refused("payload 5", payload, length, FR_ERR_CORRUPT);
  length = golden_with(full, FULL, NULL, 0, payload);
  payload[length] = 0;
  golden_expect_refused("a byte after END", payload, (uint16_t)(length + 1u),
                        FR_ERR_CORRUPT);
  golden_expect_refused("no END", payload, (uint16_t)(length - 1u),
                        FR_ERR_CORRUPT);

  /* The order of the object records. */
  length = golden_with(text_after_record, FULL, NULL, 0, payload);
  golden_expect_refused("a record before its text", payload, length,
                        FR_ERR_CORRUPT);
  length = golden_with(cells_before_record, FULL, NULL, 0, payload);
  golden_expect_refused("cells before their record", payload, length,
                        FR_ERR_CORRUPT);

  /* A second CODE with the id of the first. */
  memcpy(extra, records[GOLDEN_CODE].bytes, records[GOLDEN_CODE].length);
  length = golden_with(full, FULL, extra, records[GOLDEN_CODE].length,
                       payload);
  golden_expect_refused("a code id taken", payload, length, FR_ERR_CORRUPT);

  /* An instruction length above the limit. */
  used = 0;
  extra[used++] = 1;
  extra[used++] = (uint8_t)((s_runtime.code.base_image_count + 1u) & 0xffu);
  extra[used++] = (uint8_t)((s_runtime.code.base_image_count + 1u) >> 8);
  extra[used++] = (uint8_t)((FR_PROFILE_MAX_INSTRUCTION_BYTES + 1u) & 0xffu);
  extra[used++] = (uint8_t)((FR_PROFILE_MAX_INSTRUCTION_BYTES + 1u) >> 8);
  extra[used++] = FR_INSTRUCTION_FORMAT_VERSION;
  extra[used++] = 2;
  memset(&extra[used], FR_OP_RETURN, FR_PROFILE_MAX_INSTRUCTION_BYTES - 1u);
  used = (uint16_t)(used + FR_PROFILE_MAX_INSTRUCTION_BYTES - 1u);
  extra[used++] = 0;
  extra[used++] = 0;
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("instructions above the limit", payload, length,
                        FR_ERR_RANGE);

  /* The BIND count. */
  used = 0;
  for (uint16_t i = 0; i <= FR_PROFILE_MAX_SLOTS - 4u; i++) {
    extra[used++] = 2;
    extra[used++] = (uint8_t)((s + 1u) & 0xffu);
    extra[used++] = (uint8_t)((s + 1u) >> 8);
    extra[used++] = 2;
    extra[used++] = 0;
  }
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("too many binds", payload, length, FR_ERR_CAPACITY);

  /* The cell words of all CELLS: one-word CELLS until the words pass the
   * limit. */
  used = 0;
  for (uint16_t i = 0; i < FR_PROFILE_MAX_CELL_WORDS - 3u; i++) {
    extra[used++] = 4;
    extra[used++] = (uint8_t)(5u + i);
    extra[used++] = 0;
    extra[used++] = 1;
    extra[used++] = 0;
    extra[used++] = 0;
  }
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("too many cell words", payload, length,
                        FR_ERR_CAPACITY);

  /* The fields of all shapes: four-field shapes until the fields pass the
   * capacity. */
  used = 0;
  for (uint16_t i = 0; i < FR_RECORD_SHAPE_FIELD_CAPACITY / 4u; i++) {
    static const uint8_t fields[] = {4, 0, 1, 0, 'w', 1, 0, 'x',
                                     1, 0, 'y', 1, 0, 'z'};

    extra[used++] = 6;
    extra[used++] = (uint8_t)(5u + i);
    extra[used++] = 0;
    extra[used++] = 1;
    extra[used++] = 0;
    extra[used++] = (uint8_t)('A' + i);
    memcpy(&extra[used], fields, sizeof(fields));
    used = (uint16_t)(used + sizeof(fields));
  }
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("too many shape fields", payload, length,
                        FR_ERR_CAPACITY);

  /* The values of all records: records of P until the values pass the
   * capacity. */
  used = 0;
  for (uint16_t i = 0; i < FR_RECORD_VALUE_FIELD_CAPACITY / 2u; i++) {
    extra[used++] = 7;
    extra[used++] = (uint8_t)(5u + i);
    extra[used++] = 0;
    extra[used++] = 1;
    extra[used++] = 0;
    extra[used++] = 2;
    extra[used++] = 0;
    extra[used++] = 0;
    extra[used++] = 0;
  }
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("too many record values", payload, length,
                        FR_ERR_CAPACITY);

  /* Phase C: the name bytes of all shapes. Each shape has a name of the
   * longest length and one field. */
  used = 0;
  for (uint16_t i = 0;
       i < FR_PROFILE_MAX_RECORD_NAME_BYTES / FR_PROFILE_MAX_NAME_BYTES + 1u;
       i++) {
    extra[used++] = 6;
    extra[used++] = (uint8_t)(5u + i);
    extra[used++] = 0;
    extra[used++] = FR_PROFILE_MAX_NAME_BYTES;
    extra[used++] = 0;
    memset(&extra[used], 'A', FR_PROFILE_MAX_NAME_BYTES);
    extra[used] = (uint8_t)('A' + i);
    used = (uint16_t)(used + FR_PROFILE_MAX_NAME_BYTES);
    extra[used++] = 1;
    extra[used++] = 0;
    extra[used++] = 1;
    extra[used++] = 0;
    extra[used++] = 'v';
  }
  length = golden_with(full, FULL, extra, used, payload);
  golden_expect_refused("too many shape name bytes", payload, length,
                        FR_ERR_CAPACITY);
}

/* The object count of TEXT and BUFFER records: they share one count. */
static void test_golden_payload_6_object_count_refusals(void) {
  static uint8_t payload[2048];
  uint16_t used = 5;

  TEST_ASSERT_EQUAL(FR_OK, fr_base_image_install(&s_runtime));
  tier_eval_expect("keep is 7", "ok\n");
  memcpy(payload, "FRPO\x06", 5);
  for (uint16_t i = 0; i <= FR_PROFILE_OBJECT_TABLE_SIZE; i++) {
    payload[used++] = 10;
    payload[used++] = (uint8_t)(i & 0xffu);
    payload[used++] = (uint8_t)(i >> 8);
    payload[used++] = 1;
    payload[used++] = 0;
    payload[used++] = 0;
    payload[used++] = 0;
  }
  payload[used++] = 0xff;
  golden_expect_refused("too many buffers", payload, used, FR_ERR_CAPACITY);
  used = 5;
  for (uint16_t i = 0; i <= FR_PROFILE_OBJECT_TABLE_SIZE; i++) {
    payload[used++] = 5;
    payload[used++] = (uint8_t)(i & 0xffu);
    payload[used++] = (uint8_t)(i >> 8);
    payload[used++] = 2;
    payload[used++] = 0;
    payload[used++] = (uint8_t)('a' + i % 26u);
    payload[used++] = (uint8_t)('a' + i / 26u);
  }
  payload[used++] = 0xff;
  golden_expect_refused("too many texts", payload, used, FR_ERR_CAPACITY);
}
#endif

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_current_payload_accepts_user_tier);
  RUN_TEST(test_current_payload_accepts_library_tier);
  RUN_TEST(test_current_payload_rejects_tier_zero);
  RUN_TEST(test_current_payload_rejects_out_of_range_tier);
  RUN_TEST(test_current_payload_rejects_missing_tier);
  RUN_TEST(test_legacy_payload_rejected);
  RUN_TEST(test_encoder_emits_tier_byte_for_overlay_bind);
  RUN_TEST(test_install_library_does_not_relabel_existing_user_slot);
  RUN_TEST(test_install_library_stamps_new_overlay_slot);
  RUN_TEST(test_install_user_after_library_keeps_library_slot);
  RUN_TEST(test_install_library_stamps_value_binding_slot);
  RUN_TEST(test_wipe_user_preserves_library_word);
  RUN_TEST(test_save_preserves_library_records_from_nvs);
  RUN_TEST(test_save_preserves_library_code_word_from_nvs);
#if FR_FEATURE_TEXT
  RUN_TEST(test_save_preserves_library_text_in_code_from_nvs);
#endif
  RUN_TEST(test_save_stream_matches_staged_l1_reference);
  RUN_TEST(test_save_restore_round_trip_preserves_both_tiers);
  RUN_TEST(test_restore_preserves_runtime_library_tier);
  RUN_TEST(test_restore_does_not_reinstall_library_resources);
  RUN_TEST(test_boot_restore_applies_library_before_user);
  RUN_TEST(test_boot_restore_user_uses_pinned_library_image);
  RUN_TEST(test_boot_two_call_applies_library_before_user);
  RUN_TEST(test_user_restore_without_prior_library_returns_not_found);
  RUN_TEST(test_install_library_drops_l1_runtime_and_nvs_preserves_user);
  RUN_TEST(test_install_library_persists_replacement_l1);
  RUN_TEST(test_save_with_no_mounted_image_keeps_its_own_code);
#if FR_PROFILE_MAX_OVERLAY_NAMES > 0
  RUN_TEST(test_reinstall_keeps_the_slot_of_a_called_word);
  RUN_TEST(test_removed_word_never_takes_another_name);
  RUN_TEST(test_wipe_sequences_keep_a_called_word);
  RUN_TEST(test_reservation_lives_while_code_calls_it);
  RUN_TEST(test_rollbacks_keep_a_reservation);
  RUN_TEST(test_clear_keeps_reserved_slots_from_new_names);
  RUN_TEST(test_mount_refuses_a_name_on_a_reserved_slot);
  RUN_TEST(test_an_event_body_keeps_a_reservation);
  RUN_TEST(test_library_code_keeps_a_user_reservation);
  RUN_TEST(test_malformed_reservation_images_are_refused);
  RUN_TEST(test_random_tier_sequences_keep_the_model);
  RUN_TEST(test_a_nested_body_keeps_a_reservation);
  RUN_TEST(test_full_table_with_a_reservation_gives_the_note);
  RUN_TEST(test_each_slot_opcode_names_its_slot);
#endif
  RUN_TEST(test_library_closure_first_keeps_user_code);
  RUN_TEST(test_user_redefinition_of_library_word_survives_save);
  RUN_TEST(test_library_definition_replaces_a_user_redefinition);
  RUN_TEST(test_name_of_a_slot_with_two_binds_mounts_in_the_library_pass);
  RUN_TEST(test_save_checks_the_bind_limit_before_its_commit);
  RUN_TEST(test_install_library_keeps_an_unsaved_user_redefinition);
  RUN_TEST(test_install_library_keeps_an_unstamped_overlay);
#if FR_FEATURE_TEXT
  RUN_TEST(test_user_redefinition_of_library_text_survives_save);
#endif
#if FR_FEATURE_TEXT
  RUN_TEST(test_library_closure_first_keeps_user_text);
#endif
#if FR_FEATURE_COMPILER && FR_PROFILE_MAX_OVERLAY_NAMES > 0
  RUN_TEST(test_saved_name_tails_are_checked);
  RUN_TEST(test_longest_parameter_names_survive_save);
  RUN_TEST(test_equal_bodies_keep_their_own_names);
  RUN_TEST(test_see_keeps_a_local_apart_from_the_parameters);
  RUN_TEST(test_see_refuses_a_bad_name_run);
  RUN_TEST(test_base_image_has_no_objects);
  RUN_TEST(test_unnamed_code_above_the_parameter_limit_saves);
  RUN_TEST(test_save_refuses_a_bad_name_tail);
#if FR_FEATURE_RECORDS
  RUN_TEST(test_repeated_text_and_shape_records_are_refused);
#endif
#endif
#if FR_FEATURE_BUFFERS && FR_FEATURE_CELLS && FR_FEATURE_EVENTS &&          \
    FR_PROFILE_MAX_OVERLAY_NAMES > 0
  RUN_TEST(test_v0122_image_answers_other_release);
  RUN_TEST(test_envelope_3_refusals);
  RUN_TEST(test_golden_payload_6_decodes_and_encodes_again);
  RUN_TEST(test_golden_payload_6_refusals);
  RUN_TEST(test_golden_payload_6_structure_refusals);
  RUN_TEST(test_golden_payload_6_object_count_refusals);
#endif
  RUN_TEST(test_repl_install_library_replies_ok);
  RUN_TEST(test_repl_install_user_replies_ok);
  return UNITY_END();
}
