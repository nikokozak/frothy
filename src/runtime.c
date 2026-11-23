#include "runtime.h"

#include "event.h"
#include "handle.h"
#include "object.h"
#include "pad.h"
#include "platform.h"
#include "tagged.h"

#if FR_BYTES_CHECKED
#include <assert.h>
#endif
#include <string.h>

fr_err_t fr_runtime_init(fr_runtime_t *runtime) {
  if (runtime == NULL) {
    return FR_ERR_INVALID;
  }

  for (fr_slot_id_t slot_id = 0; slot_id < FR_PROFILE_MAX_SLOTS; slot_id++) {
    runtime->slots.current[slot_id] = fr_tagged_nil();
    runtime->slots.base[slot_id] = fr_tagged_nil();
    runtime->slots.library_base[slot_id] = fr_tagged_nil();
    runtime->slots.overlay[slot_id] = false;
    runtime->slots.library_base_present[slot_id] = false;
    runtime->slots.base_tier[slot_id] = 0;
  }
#if FR_PROFILE_MAX_OVERLAY_NAMES > 0
  for (uint16_t i = 0; i < FR_PROFILE_MAX_OVERLAY_NAMES; i++) {
    runtime->slots.overlay_names[i] = (fr_slot_project_name_entry_t){
        .storage_kind = FR_SLOT_NAME_STORAGE_OVERLAY_RAM,
        .slot_id = 0,
        .bytes = NULL,
        .length = 0,
    };
    runtime->slots.overlay_name_bytes[i][0] = '\0';
  }
  runtime->slots.overlay_name_count = 0;
#endif
  runtime->slots.base_count = 0;
  runtime->slots.count = 0;
  fr_code_reset(runtime);
  fr_native_reset(runtime);
  fr_object_reset(runtime);
  fr_handle_reset(runtime);
#if FR_FEATURE_BYTES
  fr_bytes_init(runtime);
#endif
#if FR_FEATURE_PAD
  FR_TRY(fr_pad_reset(runtime));
#endif
  memset(&runtime->events, 0, sizeof(runtime->events));
#if FR_FEATURE_NET
  memset(&runtime->tcp_handles, 0, sizeof(runtime->tcp_handles));
#endif
  runtime->interrupted = false;
  /* Only here: the depth counts live C frames, so clearing the project --
     which can only happen with none of them running -- must not touch it. */
  runtime->execution_depth = 0;
  runtime->dispatching_event = false;
  runtime->console_line_open = false;
  runtime->install_tier = FR_INSTALL_TIER_USER;
  runtime->rescue_error = FR_OK;
  runtime->rescue_error_active = false;
  runtime->diag = NULL;
  return FR_OK;
}

fr_err_t fr_runtime_clear_project(fr_runtime_t *runtime) {
  fr_err_t clear_err = FR_OK;
  fr_err_t step_err = FR_OK;

  if (runtime == NULL) {
    return FR_ERR_INVALID;
  }

  /* A failed platform close keeps its entry for a later retry (ADR 0068);
     nothing is folded into clear_err -- this path runs inside payload
     restore, where cleanup noise must not abort a restore. */
  fr_handle_close_all(runtime);
  /* Spec §5: unregister platform resources before code/slots clear so late
     callbacks cannot reach a body that is about to disappear. Report the
     first failed removal, but finish the clear so the runtime is consistent. */
#if FR_FEATURE_BLE
  clear_err = fr_platform_ble_project_clear();
  /* The project clear is authoritative for connections even when it
     errors, so any BLE entry preserved above is stale now (ADR 0068). */
  fr_handle_forget_kind(runtime, FR_HANDLE_KIND_BLE_CONNECTION);
#endif
  step_err = fr_event_clear_table(runtime);
  if (clear_err == FR_OK) {
    clear_err = step_err;
  }
  for (fr_slot_id_t slot_id = 0; slot_id < FR_PROFILE_MAX_SLOTS; slot_id++) {
    runtime->slots.current[slot_id] = runtime->slots.base[slot_id];
    runtime->slots.overlay[slot_id] = false;
  }
#if FR_PROFILE_MAX_OVERLAY_NAMES > 0
  {
    uint16_t dst = 0;
    for (uint16_t src = 0; src < runtime->slots.overlay_name_count; src++) {
      fr_slot_id_t slot_id = runtime->slots.overlay_names[src].slot_id;
      bool keep = false;

      /* A saved name stays. A reserved or taken name below the saved part
       * becomes reserved again; one at or above it goes, because no saved
       * code can name a slot that was free at the mount (ADR 0089). */
      if (runtime->slots.overlay_names[src].state == FR_SLOT_NAME_NAMED) {
        keep = slot_id < runtime->slots.base_count &&
               runtime->slots.base_tier[slot_id] != 0 &&
               runtime->slots.overlay_names[src].storage_kind !=
                   FR_SLOT_NAME_STORAGE_IMAGE;
      } else {
        keep = slot_id < runtime->slots.base_count;
        runtime->slots.overlay_names[src].state = FR_SLOT_NAME_RESERVED;
      }
      if (keep) {
        if (dst != src) {
          runtime->slots.overlay_names[dst] = runtime->slots.overlay_names[src];
          if (runtime->slots.overlay_names[src].storage_kind ==
              FR_SLOT_NAME_STORAGE_OVERLAY_RAM) {
            memcpy(runtime->slots.overlay_name_bytes[dst],
                   runtime->slots.overlay_name_bytes[src],
                   (size_t)FR_PROFILE_MAX_NAME_BYTES + 1);
            runtime->slots.overlay_names[dst].bytes =
                runtime->slots.overlay_name_bytes[dst];
          }
        }
        dst = (uint16_t)(dst + 1);
      }
    }
    for (uint16_t i = dst; i < runtime->slots.overlay_name_count; i++) {
      runtime->slots.overlay_names[i] = (fr_slot_project_name_entry_t){
          .storage_kind = FR_SLOT_NAME_STORAGE_OVERLAY_RAM,
          .slot_id = 0,
          .bytes = NULL,
          .length = 0,
      };
      runtime->slots.overlay_name_bytes[i][0] = '\0';
    }
    runtime->slots.overlay_name_count = dst;
  }
#endif
  runtime->slots.count = runtime->slots.base_count;
  fr_code_clear_overlay(runtime);
  fr_native_restore_base(runtime);
  fr_object_clear_overlay(runtime);
#if FR_FEATURE_BYTES
  fr_bytes_init(runtime);
#endif
#if FR_FEATURE_PAD
  step_err = fr_pad_reset(runtime);
  if (clear_err == FR_OK) {
    clear_err = step_err;
  }
#endif
  runtime->interrupted = false;
  runtime->rescue_error = FR_OK;
  runtime->rescue_error_active = false;
  return clear_err;
}

fr_err_t fr_runtime_reset(fr_runtime_t *runtime) {
  return fr_runtime_clear_project(runtime);
}

fr_err_t fr_console_write(fr_runtime_t *runtime, const uint8_t *bytes,
                          uint16_t length) {
  if (length == 0) {
    return FR_OK;
  }
  runtime->console_line_open = true;
  FR_TRY(fr_platform_write_bytes(bytes, length));
  runtime->console_line_open = bytes[length - 1] != '\n';
  return FR_OK;
}

fr_err_t fr_console_start_line(fr_runtime_t *runtime) {
  static const uint8_t newline = '\n';

  if (!runtime->console_line_open) {
    return FR_OK;
  }
  FR_TRY(fr_platform_write_bytes(&newline, 1));
  runtime->console_line_open = false;
  return FR_OK;
}

/* Board console ports store incoming bytes in this ring during interrupt polls. */
void fr_console_typeahead_clear(fr_console_typeahead_t *ring) {
  ring->start = 0;
  ring->count = 0;
}

void fr_console_typeahead_push(fr_console_typeahead_t *ring, uint8_t byte) {
  uint16_t slot = 0;

  if (ring->count >= FR_CONSOLE_TYPEAHEAD_BYTES) {
    /* When the ring is full, drop the newest byte and keep the read order. */
    return;
  }
  slot = (uint16_t)((ring->start + ring->count) % FR_CONSOLE_TYPEAHEAD_BYTES);
  ring->bytes[slot] = byte;
  ring->count++;
}

bool fr_console_typeahead_pop(fr_console_typeahead_t *ring, uint8_t *out_byte) {
  if (ring->count == 0) {
    return false;
  }
  *out_byte = ring->bytes[ring->start];
  ring->start = (uint16_t)((ring->start + 1u) % FR_CONSOLE_TYPEAHEAD_BYTES);
  ring->count--;
  return true;
}

bool fr_runtime_is_executing(const fr_runtime_t *runtime) {
  return runtime != NULL && runtime->execution_depth > 0;
}

void fr_runtime_interrupt(fr_runtime_t *runtime) {
  if (runtime != NULL) {
    runtime->interrupted = true;
  }
}

void fr_runtime_clear_interrupt(fr_runtime_t *runtime) {
  if (runtime != NULL) {
    runtime->interrupted = false;
  }
}

bool fr_runtime_is_interrupted(const fr_runtime_t *runtime) {
  return runtime != NULL && runtime->interrupted;
}

#if FR_FEATURE_BYTES
void fr_bytes_init(fr_runtime_t *runtime) {
  memset(&runtime->bytes, 0, sizeof(runtime->bytes));
}

fr_bytes_mark_t fr_bytes_mark(const fr_runtime_t *runtime) {
  return (fr_bytes_mark_t){.arena_used = runtime->bytes.arena_used,
                           .entry_count = runtime->bytes.entry_count};
}

fr_err_t fr_bytes_rewind(fr_runtime_t *runtime, fr_bytes_mark_t mark) {
  fr_bytes_t *bytes = &runtime->bytes;

  if (mark.entry_count > bytes->entry_count ||
      mark.arena_used > bytes->arena_used) {
    return FR_ERR_INVALID;
  }
#if FR_BYTES_CHECKED
  for (uint8_t i = mark.entry_count; i < bytes->entry_count; i++) {
    bytes->entries[i].rewinds = (uint16_t)(bytes->entries[i].rewinds + 1u);
  }
  memset(&bytes->arena[mark.arena_used], 0xA5,
         (size_t)(bytes->arena_used - mark.arena_used));
#endif
  bytes->entry_count = mark.entry_count;
  bytes->arena_used = mark.arena_used;
  return FR_OK;
}

void fr_bytes_reset(fr_runtime_t *runtime) {
#if FR_BYTES_CHECKED
  /* No VM frame may hold a value at the prompt. */
  assert(runtime->execution_depth == 0);
#endif
  (void)fr_bytes_rewind(runtime, (fr_bytes_mark_t){0});
}
#endif

fr_runtime_limits_t fr_runtime_get_limits(void) {
  return (fr_runtime_limits_t){
      .max_slots = FR_PROFILE_MAX_SLOTS,
      .max_instruction_bytes = FR_PROFILE_MAX_INSTRUCTION_BYTES,
      .max_definition_instruction_bytes =
          FR_PROFILE_MAX_DEFINITION_INSTRUCTION_BYTES,
      .max_definition_text_bytes = FR_PROFILE_MAX_DEFINITION_TEXT_BYTES,
      .max_source_render_bytes = FR_PROFILE_MAX_SOURCE_RENDER_BYTES,
      .max_code_objects = FR_PROFILE_CODE_OBJECT_TABLE_SIZE,
      .max_natives = FR_PROFILE_NATIVE_TABLE_SIZE,
      .max_handles = FR_PROFILE_MAX_HANDLES,
      .max_objects = FR_PROFILE_OBJECT_TABLE_SIZE,
      .max_cell_words = FR_PROFILE_MAX_CELL_WORDS,
      .max_text_bytes = FR_PROFILE_MAX_TEXT_BYTES,
      .max_record_name_bytes = FR_PROFILE_MAX_RECORD_NAME_BYTES,
      .max_record_fields_per_shape =
          FR_PROFILE_MAX_RECORD_FIELDS_PER_SHAPE,
      .max_record_shape_fields = FR_PROFILE_MAX_RECORD_SHAPE_FIELDS,
      .max_record_value_fields = FR_PROFILE_MAX_RECORD_VALUE_FIELDS,
      .max_pad_bytes = FR_PROFILE_PAD_BYTES,
      .max_attempt_depth = FR_PROFILE_MAX_ATTEMPT_DEPTH,
  };
}
