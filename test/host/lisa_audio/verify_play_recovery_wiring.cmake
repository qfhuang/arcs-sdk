foreach(required IN ITEMS DRIVER_SOURCE RECORD_SOURCE INTERNAL_HEADER DISPATCH_SOURCE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(READ "${DRIVER_SOURCE}" driver_text)
file(READ "${RECORD_SOURCE}" record_text)
file(READ "${INTERNAL_HEADER}" header_text)
file(READ "${DISPATCH_SOURCE}" dispatch_text)

foreach(contract IN ITEMS
        "int arcs_audio_play_rebuild_free_pool(lisa_audio_play_priv_t *priv)"
        "play_receive_free_buffer"
        "play_send_ready_buffer"
        "!priv->producer_blocked"
        "arcs_audio_play_has_outstanding_borrow(priv)"
        "xQueueReset(priv->play_queue)"
        "xQueueReset(priv->free_queue)")
    string(FIND "${driver_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR "playback recovery contract missing: ${contract}")
    endif()
endforeach()

string(FIND "${driver_text}"
       "xQueueReceive(priv->free_queue, &item, wait_timeout)"
       uninterruptible_write_index)
string(FIND "${driver_text}"
       "xQueueReceive(priv->free_queue, &item, ticks)"
       uninterruptible_borrow_index)
if(NOT uninterruptible_write_index EQUAL -1 OR
   NOT uninterruptible_borrow_index EQUAL -1)
    message(FATAL_ERROR "play API free-queue waits must be interruptible")
endif()

string(FIND "${driver_text}"
       "xQueueSendToBack(priv->play_queue, &item, wait_timeout)"
       uninterruptible_ready_send_index)
if(NOT uninterruptible_ready_send_index EQUAL -1)
    message(FATAL_ERROR "play API READY-queue send must be interruptible")
endif()

string(FIND "${header_text}"
       "int arcs_audio_play_rebuild_free_pool(lisa_audio_play_priv_t *priv);"
       declaration_index)
if(declaration_index EQUAL -1)
    message(FATAL_ERROR "playback rebuild declaration is missing")
endif()

string(FIND "${dispatch_text}"
       "arcs_audio_play_rebuild_free_pool(&priv->play)"
       dispatch_call_index)
if(dispatch_call_index EQUAL -1)
    message(FATAL_ERROR "dispatcher recovery does not rebuild the playback pool")
endif()

string(FIND "${dispatch_text}"
       "static void audio_handle_pending_recovery(lisa_audio_priv_t *priv)"
       recovery_start)
if(recovery_start EQUAL -1)
    message(FATAL_ERROR "dispatcher recovery handler is missing")
endif()
string(SUBSTRING "${dispatch_text}" ${recovery_start} -1 recovery_text)

foreach(contract IN ITEMS
        "priv->recovery_record_restart_required"
        "priv->recovery_play_restart_required"
        "LISA_AUDIO_IOCTL_RECORD_START"
        "LISA_AUDIO_IOCTL_PLAY_START"
        "Audio recovery started"
        "Audio recovery completed"
        "Audio recovery failed")
    string(FIND "${recovery_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR
                "dispatcher recovery restart/log contract missing: ${contract}")
    endif()
endforeach()

foreach(contract IN ITEMS
        "AUDIO_PAIR_STALL_TIMEOUT_MS"
        "lisa_audio_pair_wait_update"
        "Audio pair stalled")
    string(FIND "${dispatch_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR
                "dispatcher pair-stall contract missing: ${contract}")
    endif()
endforeach()

foreach(contract IN ITEMS
        "Record READY->READING ownership failure"
        "Record READING->FREE ownership failure")
    string(FIND "${record_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR
                "record ownership recovery/log contract missing: ${contract}")
    endif()
endforeach()

foreach(contract IN ITEMS
        "Echo READY->READING ownership failure"
        "Echo READING->FREE ownership failure")
    string(FIND "${driver_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR
                "echo ownership recovery/log contract missing: ${contract}")
    endif()
endforeach()

string(FIND "${recovery_text}" "priv->play.producer_blocked = true;"
       block_index)
string(FIND "${recovery_text}" "audio_play_api_wait_idle(priv)" idle_index)
string(FIND "${recovery_text}"
       "arcs_audio_play_rebuild_free_pool(&priv->play)" rebuild_index)
if(block_index EQUAL -1 OR idle_index EQUAL -1 OR rebuild_index EQUAL -1 OR
   NOT block_index LESS idle_index OR NOT idle_index LESS rebuild_index)
    message(FATAL_ERROR
            "playback rebuild must follow producer block and play API idle")
endif()

string(SUBSTRING "${recovery_text}" ${idle_index} -1 after_idle_text)
string(FIND "${after_idle_text}"
       "play_second_stop_ret = arcs_audio_play_control(" second_stop_index)
string(FIND "${after_idle_text}"
       "arcs_audio_play_rebuild_free_pool(&priv->play)" after_idle_rebuild_index)
if(second_stop_index EQUAL -1 OR after_idle_rebuild_index EQUAL -1 OR
   NOT second_stop_index LESS after_idle_rebuild_index)
    message(FATAL_ERROR
            "playback rebuild must follow the post-idle HAL stop/abort")
endif()

string(FIND "${dispatch_text}"
       "priv->dispatch_quiesce_requested ||\n        (priv->play_api_blocked && !returning_borrowed)"
       borrowed_gate_index)
if(borrowed_gate_index EQUAL -1)
    message(FATAL_ERROR
            "quiesce must close the borrowed-return gate before API idle")
endif()

string(REGEX MATCHALL
       "return play_return_borrowed_buffer\\(priv, \\(void \\*\\)buffer\\)[ \t\r\n]*\\? 0[ \t\r\n]*: LISA_DEVICE_ERR_IO;"
       borrowed_drop_returns "${driver_text}")
list(LENGTH borrowed_drop_returns borrowed_drop_return_count)
if(borrowed_drop_return_count LESS 2)
    message(FATAL_ERROR
            "a returned borrowed buffer must not report BUSY ownership")
endif()

string(FIND "${dispatch_text}"
       "static void audio_dispatch_resume_recovery(lisa_audio_priv_t *priv)"
       resume_recovery_start)
if(resume_recovery_start EQUAL -1)
    message(FATAL_ERROR "recovery resume helper is missing")
endif()
string(SUBSTRING "${dispatch_text}" ${resume_recovery_start} -1
       resume_recovery_tail)
string(FIND "${resume_recovery_tail}" "static int audio_record_config("
       resume_recovery_end)
if(resume_recovery_end EQUAL -1)
    message(FATAL_ERROR "cannot isolate recovery resume helper")
endif()
string(SUBSTRING "${resume_recovery_tail}" 0 ${resume_recovery_end}
       resume_recovery_text)
string(FIND "${resume_recovery_text}"
       "priv->dispatch_quiesce_requested = false;" resume_quiesce_index)
string(FIND "${resume_recovery_text}"
       "priv->play_api_blocked = false;" resume_api_unblock_index)
string(FIND "${resume_recovery_text}"
       "priv->play.producer_blocked = false;" resume_producer_unblock_index)
if(resume_quiesce_index EQUAL -1 OR NOT resume_api_unblock_index EQUAL -1 OR
   NOT resume_producer_unblock_index EQUAL -1)
    message(FATAL_ERROR
            "recovery retry must open only the borrowed-return window")
endif()

string(FIND "${recovery_text}"
       "vTaskDelay(pdMS_TO_TICKS(AUDIO_RECOVERY_RETRY_DELAY_MS))"
       bounded_retry_index)
string(FIND "${recovery_text}"
       "audio_dispatch_wait_for_borrowed_return(priv)"
       unbounded_borrow_wait_index)
if(bounded_retry_index EQUAL -1 OR NOT unbounded_borrow_wait_index EQUAL -1)
    message(FATAL_ERROR
            "BORROWED recovery must use a bounded retry window")
endif()

string(FIND "${recovery_text}"
       "priv->record_running = priv->recovery_record_restart_required;"
       recovery_success_index)
if(recovery_success_index EQUAL -1)
    message(FATAL_ERROR "cannot isolate successful recovery completion")
endif()
string(SUBSTRING "${recovery_text}" ${recovery_success_index} -1
       recovery_success_text)
foreach(contract IN ITEMS
        "audio_log_ownership_diag(\"record\", &priv->record.ownership_diag);"
        "audio_log_ownership_diag(\"echo\", &priv->play.echo_ownership_diag);")
    string(FIND "${recovery_success_text}" "${contract}" contract_index)
    if(contract_index EQUAL -1)
        message(FATAL_ERROR
                "successful recovery must log and rearm ownership diagnostics: ${contract}")
    endif()
endforeach()

string(REGEX MATCH
       "LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE,[ \t\r\n]*NULL,[ \t\r\n]*echo_buf, event"
       soft_echo_replacement_diag "${driver_text}")
if(soft_echo_replacement_diag STREQUAL "")
    message(FATAL_ERROR
            "soft echo must report a non-free replacement in the replacement field")
endif()

string(FIND "${dispatch_text}"
       "if (priv->recovery_active || priv->dispatch_quiesce_requested)"
       recovery_control_gate_index)
if(recovery_control_gate_index EQUAL -1)
    message(FATAL_ERROR
            "external control/config must stay blocked during recovery retries")
endif()

string(FIND "${dispatch_text}"
       "static void audio_dispatch_resume(lisa_audio_priv_t *priv)"
       resume_start)
string(FIND "${dispatch_text}"
       "static void audio_dispatch_resume_recovery(lisa_audio_priv_t *priv)"
       resume_end)
if(resume_start EQUAL -1 OR resume_end EQUAL -1 OR
   NOT resume_start LESS resume_end)
    message(FATAL_ERROR "cannot isolate dispatcher resume helper")
endif()
math(EXPR resume_length "${resume_end} - ${resume_start}")
string(SUBSTRING "${dispatch_text}" ${resume_start} ${resume_length}
       resume_text)
string(FIND "${resume_text}" "priv->recovery_active = false;"
       recovery_active_clear_index)
if(recovery_active_clear_index EQUAL -1)
    message(FATAL_ERROR
            "recovery_active must be cleared under the dispatcher mutex")
endif()

string(FIND "${recovery_text}"
       "lisa_audio_request_recovery(&priv->record.recovery_pending"
       retry_rearms_record_index)
string(FIND "${recovery_text}"
       "lisa_audio_request_recovery(&priv->play.recovery_pending"
       retry_rearms_play_index)
if(NOT retry_rearms_record_index EQUAL -1 OR
   NOT retry_rearms_play_index EQUAL -1)
    message(FATAL_ERROR
            "recovery_active must retry without re-arming both submodules")
endif()

string(FIND "${driver_text}" "case LISA_AUDIO_IOCTL_PLAY_STOP:" play_stop_start)
if(play_stop_start EQUAL -1)
    message(FATAL_ERROR "play STOP handler is missing")
endif()
string(SUBSTRING "${driver_text}" ${play_stop_start} -1 play_stop_tail)
string(FIND "${play_stop_tail}" "case LISA_AUDIO_IOCTL_PLAY_SET_GAIN:"
       play_stop_end)
if(play_stop_end EQUAL -1)
    message(FATAL_ERROR "cannot isolate play STOP handler")
endif()
string(SUBSTRING "${play_stop_tail}" 0 ${play_stop_end} play_stop_text)
string(FIND "${play_stop_text}"
       "play_release_dma_ownership_after_abort(priv)"
       ownership_release_index)
string(FIND "${play_stop_text}"
       "if (!dma_buffers_returned) {\n            return LISA_DEVICE_ERR_IO;"
       ownership_blocks_rebuild_index)
if(ownership_release_index EQUAL -1 OR
   NOT ownership_blocks_rebuild_index EQUAL -1)
    message(FATAL_ERROR
            "successful HAL abort must allow forced playback-pool rebuild")
endif()

string(FIND "${dispatch_text}"
       "static int audio_play_get_buffer(lisa_device_t *dev"
       get_buffer_start)
if(get_buffer_start EQUAL -1)
    message(FATAL_ERROR "play get-buffer wrapper is missing")
endif()
string(SUBSTRING "${dispatch_text}" ${get_buffer_start} -1 get_buffer_tail)
string(FIND "${get_buffer_tail}" "static int audio_play_control("
       get_buffer_end)
if(get_buffer_end EQUAL -1)
    message(FATAL_ERROR "cannot isolate play get-buffer wrapper")
endif()
string(SUBSTRING "${get_buffer_tail}" 0 ${get_buffer_end} get_buffer_text)
string(FIND "${get_buffer_text}" "if (priv->play.recovery_pending)"
       get_buffer_pending_index)
string(FIND "${get_buffer_text}" "audio_dispatch_wakeup();"
       get_buffer_wakeup_index)
if(get_buffer_pending_index EQUAL -1 OR get_buffer_wakeup_index EQUAL -1 OR
   NOT get_buffer_pending_index LESS get_buffer_wakeup_index)
    message(FATAL_ERROR
            "get-buffer ownership failure must wake dispatcher recovery")
endif()
